// Door-lock sensor: ESP32-S3 + GY-271 magnetometer.
//
// A magnet on the lock's thumb-turn/latch changes the magnetic field at the sensor as the
// lock turns. This firmware samples and smooths the field, classifies it as locked/unlocked
// against two calibrated reference vectors, and writes the state to Firebase Realtime
// Database whenever it changes. The phone app reads the state from there, and sets the
// calibration by writing /devices/<id>/config, which the device streams.

#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <Wire.h>
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "Classifier.h"
#include "Cloud.h"
#include "Magnetometer.h"
#include "Ota.h"
#include "StatusLed.h"
#include "config.h"

namespace {

char deviceId[32];

// ---- sensor state
Magnetometer mag;
bool magOk = false;
uint32_t lastMagInitMs = 0;
uint32_t lastSampleMs = 0;
uint8_t readFailures = 0;
uint32_t sampleCount = 0;  // samples since (re)init
MagReading lastRaw{};
Vec3 filtered{};

// ---- classification
Classifier classifier;
Preferences prefs;
bool statePublished = false;
LockState publishedState = LockState::Uncalibrated;

struct Calibration {
  Vec3 unlocked, locked;
  bool overflowIsLocked;  // config/calibration/unlockedOverflow is false (section 5.2)
};
struct CalibrationV1 {  // NVS layout before 2.5: no overflow flag
  Vec3 unlocked, locked;
};

enum class Sample : uint8_t { None, InRange, Overflow };

struct Thresholds {
  float lockAbove, unlockBelow;
};
constexpr Thresholds kDefaultThresholds{LOCK_T_HIGH, LOCK_T_LOW};

// ---- wifi / diagnostics
bool wifiWasConnected = false;
uint32_t wifiDownSinceMs = 0;  // start of the current outage (boot counts as one)
uint32_t lastWifiKickMs = 0;
// Written by the Wi-Fi event task, read by the loop (single-word writes, no lock).
volatile uint8_t lastDropReason = 0;
volatile uint32_t dropEvents = 0;  // every disconnect event, including failed reconnect attempts
uint32_t dropEventsAtDown = 0;
uint32_t lastPrintMs = 0;

// ---- status LED
statusled::Pattern ledPattern = statusled::Pattern::Off;
uint32_t ledSeenOk = 0;

bool sensorReady() { return magOk && sampleCount >= WARMUP_SAMPLES; }

// ------------------------------------------------------------------ sensor

void initSensor(uint32_t now) {
  lastMagInitMs = now;
  magOk = mag.begin(Wire);
  readFailures = 0;
  sampleCount = 0;
  if (magOk) {
    Serial.printf("[mag] found %s at 0x%02X\n", mag.chipName(), mag.address());
  } else {
    Serial.println("[mag] no GY-271 found on I2C (checked 0x0D, 0x2C, 0x1E) - check wiring");
  }
}

// InRange: a new filtered sample is available. Overflow: the sensor's range was exceeded;
// the sample's values are meaningless, so it's kept out of the filter (and out of the
// warm-up count), and `filtered` still holds the last in-range value.
Sample sampleSensor(uint32_t now) {
  if (!magOk) {
    if (now - lastMagInitMs >= SENSOR_RETRY_MS) initSensor(now);
    return Sample::None;
  }
  if (now - lastSampleMs < SAMPLE_INTERVAL_MS) return Sample::None;
  lastSampleMs = now;

  MagReading r;
  if (!mag.read(r)) {
    if (++readFailures >= MAX_READ_FAILURES) {
      Serial.println("[mag] repeated read failures, re-initialising");
      magOk = false;
      initSensor(now);
    }
    return Sample::None;
  }
  readFailures = 0;
  lastRaw = r;
  if (r.overflow) return Sample::Overflow;

  if (sampleCount == 0) {
    filtered = {r.x, r.y, r.z};
  } else {
    filtered.x += FILTER_ALPHA * (r.x - filtered.x);
    filtered.y += FILTER_ALPHA * (r.y - filtered.y);
    filtered.z += FILTER_ALPHA * (r.z - filtered.z);
  }
  if (sampleCount < UINT32_MAX) sampleCount++;
  return Sample::InRange;
}

// ------------------------------------------------------------------ calibration storage

bool sameVec(const Vec3 &a, const Vec3 &b) { return a.x == b.x && a.y == b.y && a.z == b.z; }

bool sameCal(const Calibration &a, const Calibration &b) {
  return sameVec(a.unlocked, b.unlocked) && sameVec(a.locked, b.locked) && a.overflowIsLocked == b.overflowIsLocked;
}

bool readStoredCal(Calibration *out) {
  const size_t len = prefs.getBytesLength("cal");
  if (len == sizeof(Calibration)) return prefs.getBytes("cal", out, sizeof(*out)) == sizeof(*out);
  CalibrationV1 v1;
  if (len == sizeof(v1) && prefs.getBytes("cal", &v1, sizeof(v1)) == sizeof(v1)) {
    *out = {v1.unlocked, v1.locked, false};  // unknown whether unlocked overflowed: don't assume
    return true;
  }
  return false;
}

void applyCalibration(const Calibration *cal, bool persist) {
  if (!cal) {
    if (classifier.calibrated()) Serial.println("[cal] calibration cleared");
    classifier.clearReferences();
    if (persist) prefs.remove("cal");
    return;
  }
  if (!classifier.setReferences(cal->unlocked, cal->locked, cal->overflowIsLocked)) {
    Serial.printf("[cal] rejected: locked and unlocked readings are less than %.0f uT apart\n",
                  (double)MIN_CAL_SEPARATION_UT);
    if (persist) prefs.remove("cal");
    return;
  }
  Serial.printf("[cal] unlocked=(%.1f, %.1f, %.1f) locked=(%.1f, %.1f, %.1f), overflow means %s\n",
                cal->unlocked.x, cal->unlocked.y, cal->unlocked.z, cal->locked.x, cal->locked.y, cal->locked.z,
                cal->overflowIsLocked ? "locked" : "unknown");
  if (persist) prefs.putBytes("cal", cal, sizeof(*cal));
}

void loadCalibration() {
  Calibration cal;
  if (readStoredCal(&cal)) {
    applyCalibration(&cal, false);
  } else {
    Serial.println("[cal] no stored calibration");
  }
}

// nullptr = use the config.h defaults. Like the calibration, the app's values are kept in NVS
// so they apply from boot, before the first config fetch.
// onConfig only passes valid values, so a failure here means corrupt NVS.
void applyThresholds(const Thresholds *thr, bool persist) {
  const Thresholds &t = thr ? *thr : kDefaultThresholds;
  if (!classifier.setThresholds(t.lockAbove, t.unlockBelow)) {
    Serial.println("[thr] stored thresholds invalid, using defaults");
    classifier.setThresholds(kDefaultThresholds.lockAbove, kDefaultThresholds.unlockBelow);
    prefs.remove("thr");
    return;
  }
  Serial.printf("[thr] locked above t=%.2f, unlocked below t=%.2f (%s)\n", (double)t.lockAbove,
                (double)t.unlockBelow, thr ? "from app" : "defaults");
  if (persist) {
    if (thr) prefs.putBytes("thr", thr, sizeof(*thr));
    else prefs.remove("thr");
  }
}

void loadThresholds() {
  Thresholds thr;
  const bool have =
      prefs.getBytesLength("thr") == sizeof(thr) && prefs.getBytes("thr", &thr, sizeof(thr)) == sizeof(thr);
  applyThresholds(have ? &thr : nullptr, false);
}

// ------------------------------------------------------------------ config JSON
//
// /config is small and written only by our app, so a minimal scanner is enough:
//   {"calibration":{"locked":{"x":..,"y":..,"z":..},"unlocked":{...}},"liveNonce":123,
//    "thresholds":{"lockAbove":0.3,"unlockBelow":0.15}}

// Finds `"key"` followed by ':' inside [s, e) and returns a pointer to the value.
const char *findValue(const char *s, const char *e, const char *key) {
  const size_t klen = strlen(key);
  for (const char *p = s; p + klen + 2 <= e; p++) {
    if (*p != '"' || strncmp(p + 1, key, klen) != 0 || p[klen + 1] != '"') continue;
    const char *q = p + klen + 2;
    while (q < e && isspace((unsigned char)*q)) q++;
    if (q >= e || *q != ':') continue;
    q++;
    while (q < e && isspace((unsigned char)*q)) q++;
    return q < e ? q : nullptr;
  }
  return nullptr;
}

// If the value of `key` is an object, sets [*ob, *oe) to its span.
bool findObject(const char *s, const char *e, const char *key, const char **ob, const char **oe) {
  const char *v = findValue(s, e, key);
  if (!v || *v != '{') return false;
  int depth = 0;
  for (const char *p = v; p < e; p++) {
    if (*p == '{') depth++;
    else if (*p == '}' && --depth == 0) {
      *ob = v;
      *oe = p + 1;
      return true;
    }
  }
  return false;
}

bool findNumber(const char *s, const char *e, const char *key, double *out) {
  const char *v = findValue(s, e, key);
  if (!v) return false;
  char *end = nullptr;
  const double d = strtod(v, &end);
  if (end == v || end > e || !isfinite(d)) return false;
  *out = d;
  return true;
}

bool findBool(const char *s, const char *e, const char *key, bool *out) {
  const char *v = findValue(s, e, key);
  if (!v) return false;
  if (e - v >= 4 && strncmp(v, "true", 4) == 0) *out = true;
  else if (e - v >= 5 && strncmp(v, "false", 5) == 0) *out = false;
  else return false;
  return true;
}

bool findVec(const char *s, const char *e, const char *key, Vec3 *out) {
  const char *ob, *oe;
  double x, y, z;
  if (!findObject(s, e, key, &ob, &oe)) return false;
  if (!findNumber(ob, oe, "x", &x) || !findNumber(ob, oe, "y", &y) || !findNumber(ob, oe, "z", &z)) return false;
  *out = {(float)x, (float)y, (float)z};
  return true;
}

// Thresholds: absent or invalid means the config.h defaults (an invalid pair is logged).
void onConfigThresholds(const char *s, const char *e) {
  const char *tb, *te;
  double lockAbove, unlockBelow;
  Thresholds thr;
  bool have = false;
  if (findObject(s, e, "thresholds", &tb, &te)) {
    if (findNumber(tb, te, "lockAbove", &lockAbove) && findNumber(tb, te, "unlockBelow", &unlockBelow) &&
        Classifier::validThresholds((float)lockAbove, (float)unlockBelow)) {
      thr = {(float)lockAbove, (float)unlockBelow};
      have = true;
    } else {
      Serial.println("[thr] config/thresholds ignored: needs 0 < unlockBelow < lockAbove < 1");
    }
  }
  const Thresholds &want = have ? thr : kDefaultThresholds;
  if (want.lockAbove == classifier.lockAbove() && want.unlockBelow == classifier.unlockBelow()) {
    // Same values already in use; just make sure NVS agrees (e.g. app values equal to defaults).
    if (!have && prefs.isKey("thr")) prefs.remove("thr");
    if (have && !prefs.isKey("thr")) prefs.putBytes("thr", &thr, sizeof(thr));
    return;
  }
  applyThresholds(have ? &thr : nullptr, true);
}

void onConfig(const char *json) {
  const char *s = json, *e = json + strlen(json);

  double nonce = 0;
  findNumber(s, e, "liveNonce", &nonce);
  cloud::noteLiveNonce((uint32_t)nonce, millis());

  onConfigThresholds(s, e);

  // The database is the source of truth: no complete calibration there means uncalibrated.
  const char *cb, *ce;
  Calibration cal;
  const bool have = findObject(s, e, "calibration", &cb, &ce) && findVec(cb, ce, "unlocked", &cal.unlocked) &&
                    findVec(cb, ce, "locked", &cal.locked);
  if (have) {
    // Overflow counts as locked only if the app recorded that the unlocked capture didn't
    // overflow. Missing (older app or calibration) means we don't know: overflow -> unknown.
    bool unlockedOverflow = true;
    findBool(cb, ce, "unlockedOverflow", &unlockedOverflow);
    cal.overflowIsLocked = !unlockedOverflow;
  }

  Calibration stored;
  const bool haveStored = classifier.calibrated() && prefs.getBytesLength("cal") == sizeof(stored) &&
                          prefs.getBytes("cal", &stored, sizeof(stored)) == sizeof(stored);
  if (have && haveStored && sameCal(cal, stored)) return;
  if (!have && !classifier.calibrated()) return;
  applyCalibration(have ? &cal : nullptr, true);
}

// ------------------------------------------------------------------ state

void updateState(uint32_t now, Sample sample) {
  if (!magOk) {
    classifier.setSensorError();
  } else if (sample == Sample::Overflow) {
    // No warm-up needed: the verdict doesn't use the filter. So a device that boots with
    // the lock already locked (and overflowing) still reports.
    classifier.updateOverflow(now);
    // Live shows the last in-range smoothed value, or the raw one if there's none yet.
    cloud::offerLive(sampleCount > 0 ? filtered : Vec3{lastRaw.x, lastRaw.y, lastRaw.z}, true);
  } else if (sample == Sample::InRange && sensorReady()) {
    classifier.update(filtered, now);
    cloud::offerLive(filtered, false);
  } else if (!sensorReady()) {
    return;  // still warming up: keep the previous state
  }

  if (!statePublished || classifier.state() != publishedState) {
    statePublished = true;
    publishedState = classifier.state();
    Serial.printf("[state] %s\n", lockStateName(publishedState));
    cloud::publishState(publishedState);
  }
}

// ------------------------------------------------------------------ restarts

// The last resort when the device can't get back online by itself (DESIGN.md 5.6 and 5.5).
// A reboot is what fixed the 2026-12-20 outage, and it starts Wi-Fi, TLS and sign-in clean.
[[noreturn]] void restartBecause(const char *why, uint32_t forMs) {
  Serial.printf("[boot] %s for %lu s, restarting\n", why, (unsigned long)(forMs / 1000));
  Serial.flush();
  ESP.restart();
  while (true) {
  }
}

// ------------------------------------------------------------------ wifi

// Runs on the Wi-Fi event task: only record, the loop does the logging.
void onWifiDisconnected(arduino_event_id_t, arduino_event_info_t info) {
  lastDropReason = info.wifi_sta_disconnected.reason;
  dropEvents = dropEvents + 1;
}

const char *dropReasonName() {
  const uint8_t r = lastDropReason;
  return r ? WiFi.STA.disconnectReasonName((wifi_err_reason_t)r) : "none";
}

// The core reconnects by itself after a drop (setAutoReconnect). This used to call
// WiFi.disconnect() + WiFi.begin() every 10 s, but the core treats our disconnect as
// "voluntary" and stops its own reconnect, so an attempt slower than 10 s could never
// finish. Now we only nudge with WiFi.reconnect(), which doesn't disconnect first, and
// restart if nothing works for WIFI_RESTART_AFTER_MS.
void ensureWifi(uint32_t now) {
  const bool connected = WiFi.status() == WL_CONNECTED;
  if (connected != wifiWasConnected) {
    wifiWasConnected = connected;
    if (connected) {
      Serial.printf("[wifi] connected after %lu s, ip=%s rssi=%d\n", (unsigned long)((now - wifiDownSinceMs) / 1000),
                    WiFi.localIP().toString().c_str(), WiFi.RSSI());
    } else {
      wifiDownSinceMs = now;
      lastWifiKickMs = now;
      dropEventsAtDown = dropEvents;
      Serial.printf("[wifi] disconnected (reason: %s)\n", dropReasonName());
    }
  }
  if (connected) return;

  if (now - wifiDownSinceMs >= WIFI_RESTART_AFTER_MS) restartBecause("no Wi-Fi", WIFI_RESTART_AFTER_MS);
  if (now - lastWifiKickMs >= WIFI_KICK_MS) {
    lastWifiKickMs = now;
    Serial.printf("[wifi] still disconnected after %lu s (%lu failed attempts, last reason: %s), retrying\n",
                  (unsigned long)((now - wifiDownSinceMs) / 1000), (unsigned long)(dropEvents - dropEventsAtDown),
                  dropReasonName());
    WiFi.reconnect();
  }
}

// ------------------------------------------------------------------ status LED

// Priority: updating > error (sensor lost or Firebase failing) > offline (no Wi-Fi / still
// connecting) > online.
void updateLed() {
  using statusled::Pattern;
  const cloud::Link link = cloud::link(millis());
  Pattern p;
  if (ota::busy()) p = Pattern::Updating;
  else if (!magOk || link == cloud::Link::Error) p = Pattern::Error;
  else if (link == cloud::Link::Online) p = Pattern::Online;
  else p = Pattern::Offline;

  // Set every time (a single-byte write): the OTA start handler sets Updating directly, so
  // after a failed update the LED must be put back even though `p` didn't change here.
  statusled::set(p);
  if (p != ledPattern) {
    ledPattern = p;
    Serial.printf("[led] %s\n", statusled::patternName(p));
  }

  const uint32_t ok = cloud::okCount();
  if (ok != ledSeenOk) {
    ledSeenOk = ok;
    statusled::flash();
  }
}

// ------------------------------------------------------------------ diagnostics

void printStatus(uint32_t now) {
  if (PRINT_INTERVAL_MS == 0 || now - lastPrintMs < PRINT_INTERVAL_MS) return;
  lastPrintMs = now;
  if (!magOk || (!sensorReady() && !lastRaw.overflow)) return;

  const float m = sqrtf(filtered.x * filtered.x + filtered.y * filtered.y + filtered.z * filtered.z);
  Serial.printf("[mag] x=%8.2f y=%8.2f z=%8.2f |B|=%8.2f uT", filtered.x, filtered.y, filtered.z, m);
  if (classifier.calibrated()) {
    Serial.printf("  t=%5.2f off=%6.1f", classifier.lastT(), classifier.lastOffAxis());
  }
  Serial.printf("  %s%s\n", lockStateName(classifier.state()),
                lastRaw.overflow ? "  OVERFLOW (magnet too close)" : "");
}

}  // namespace

// ------------------------------------------------------------------ arduino

void setup() {
  statusled::begin(STATUS_LED_PIN, STATUS_LED_ACTIVE_LOW);
  statusled::set(statusled::Pattern::Offline);  // powered, not connected yet

  Serial.begin(115200);
  delay(1500);  // give USB CDC a moment so early logs aren't lost

  if (sizeof(DEVICE_ID) > 1) {
    snprintf(deviceId, sizeof(deviceId), "%s", DEVICE_ID);
  } else {
    const uint64_t mac = ESP.getEfuseMac();  // byte 0 of the MAC is the low byte
    snprintf(deviceId, sizeof(deviceId), "door-%02x%02x%02x", (uint8_t)(mac >> 24), (uint8_t)(mac >> 32),
             (uint8_t)(mac >> 40));
  }
  Serial.printf("\n[boot] %s firmware %s\n", deviceId, FIRMWARE_VERSION);
  ota::begin(deviceId);

  prefs.begin("door", false);
  loadThresholds();
  loadCalibration();

  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN, I2C_FREQ_HZ);
  initSensor(millis());

  WiFi.mode(WIFI_STA);
  WiFi.setHostname(deviceId);
  WiFi.setSleep(false);  // lower latency; the board is assumed to be mains/USB powered
  WiFi.setAutoReconnect(true);
  WiFi.onEvent(onWifiDisconnected, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  wifiDownSinceMs = lastWifiKickMs = millis();
  Serial.printf("[wifi] connecting to \"%s\"...\n", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  cloud::begin(deviceId, onConfig);
}

void loop() {
  const uint32_t now = millis();
  const Sample sample = sampleSensor(now);
  updateState(now, sample);
  ensureWifi(now);
  ota::loop(now);
  cloud::loop(now);
  if (cloud::stalled(now)) restartBecause("Wi-Fi up but no Firebase success", CLOUD_RESTART_AFTER_MS);
  updateLed();
  printStatus(now);
  delay(5);
}
