// Door-lock sensor: ESP32-S3 + GY-271 magnetometer.
//
// A magnet on the lock's thumb-turn/latch changes the magnetic field at the sensor
// as the lock turns. This firmware samples the field, smooths it, and POSTs JSON
// readings to a C# server on the LAN. The server decides "locked"/"unlocked" by
// comparing readings against calibrated reference vectors.

#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <Wire.h>
#include <math.h>

#include "Magnetometer.h"
#include "config.h"

namespace {

struct Vec3 {
  float x, y, z;
};

float distance(const Vec3 &a, const Vec3 &b) {
  float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
  return sqrtf(dx * dx + dy * dy + dz * dz);
}

// wrap-safe "has `deadline` passed"
bool reached(uint32_t now, uint32_t deadline) { return (int32_t)(now - deadline) >= 0; }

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

// ---- reporting state
uint32_t seq = 0;
bool bootSent = false;
bool anyAttempt = false;
bool lastSendFailed = false;
uint32_t lastAttemptMs = 0;
uint32_t lastSendOkMs = 0;
bool haveLastSent = false;
Vec3 lastSent{};
bool settlePending = false;
uint32_t settleDueMs = 0;

// ---- wifi / diagnostics
uint32_t lastWifiAttemptMs = 0;
bool wifiWasConnected = false;
uint32_t lastPrintMs = 0;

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

void sampleSensor(uint32_t now) {
  if (!magOk) {
    if (now - lastMagInitMs >= SENSOR_RETRY_MS) initSensor(now);
    return;
  }
  if (now - lastSampleMs < SAMPLE_INTERVAL_MS) return;
  lastSampleMs = now;

  MagReading r;
  if (!mag.read(r)) {
    if (++readFailures >= MAX_READ_FAILURES) {
      Serial.println("[mag] repeated read failures, re-initialising");
      magOk = false;
      haveLastSent = false;  // report immediately once it comes back
      initSensor(now);
    }
    return;
  }
  readFailures = 0;
  lastRaw = r;

  if (sampleCount == 0) {
    filtered = {r.x, r.y, r.z};
  } else {
    filtered.x += FILTER_ALPHA * (r.x - filtered.x);
    filtered.y += FILTER_ALPHA * (r.y - filtered.y);
    filtered.z += FILTER_ALPHA * (r.z - filtered.z);
  }
  if (sampleCount < UINT32_MAX) sampleCount++;
}

// ------------------------------------------------------------------ wifi

void ensureWifi(uint32_t now) {
  bool connected = WiFi.status() == WL_CONNECTED;
  if (connected != wifiWasConnected) {
    wifiWasConnected = connected;
    if (connected) {
      Serial.printf("[wifi] connected, ip=%s rssi=%d\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
    } else {
      Serial.println("[wifi] disconnected");
    }
  }
  if (connected) return;

  if (now - lastWifiAttemptMs >= WIFI_RETRY_MS) {
    lastWifiAttemptMs = now;
    Serial.printf("[wifi] connecting to \"%s\"...\n", WIFI_SSID);
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  }
}

// ------------------------------------------------------------------ http

// JSON body. Property names are camelCase to match ASP.NET Core's default
// System.Text.Json web settings.
int buildPayload(char *buf, size_t cap, const char *reason) {
  const unsigned long s = seq;
  const unsigned long up = millis();
  const int rssi = WiFi.RSSI();

  if (!sensorReady()) {
    return snprintf(buf, cap,
                    "{\"deviceId\":\"%s\",\"firmware\":\"%s\",\"seq\":%lu,\"uptimeMs\":%lu,"
                    "\"reason\":\"%s\",\"rssi\":%d,\"sensorOk\":false,\"sensor\":\"%s\","
                    "\"x\":null,\"y\":null,\"z\":null,\"magnitude\":null,"
                    "\"rawX\":null,\"rawY\":null,\"rawZ\":null,\"overflow\":false}",
                    deviceId, FIRMWARE_VERSION, s, up, reason, rssi, mag.chipName());
  }

  const float m = sqrtf(filtered.x * filtered.x + filtered.y * filtered.y + filtered.z * filtered.z);
  return snprintf(buf, cap,
                  "{\"deviceId\":\"%s\",\"firmware\":\"%s\",\"seq\":%lu,\"uptimeMs\":%lu,"
                  "\"reason\":\"%s\",\"rssi\":%d,\"sensorOk\":true,\"sensor\":\"%s\","
                  "\"x\":%.2f,\"y\":%.2f,\"z\":%.2f,\"magnitude\":%.2f,"
                  "\"rawX\":%d,\"rawY\":%d,\"rawZ\":%d,\"overflow\":%s}",
                  deviceId, FIRMWARE_VERSION, s, up, reason, rssi, mag.chipName(),
                  filtered.x, filtered.y, filtered.z, m,
                  lastRaw.rawX, lastRaw.rawY, lastRaw.rawZ, lastRaw.overflow ? "true" : "false");
}

bool postJson(const char *body, int len) {
  WiFiClient client;
  HTTPClient http;
  http.setConnectTimeout(HTTP_TIMEOUT_MS);
  http.setTimeout(HTTP_TIMEOUT_MS);
  if (!http.begin(client, SERVER_URL)) {
    Serial.println("[http] bad SERVER_URL");
    return false;
  }
  http.addHeader("Content-Type", "application/json");
  if (sizeof(API_KEY) > 1) http.addHeader("X-Api-Key", API_KEY);

  int code = http.POST((uint8_t *)body, len);
  http.end();

  if (code >= 200 && code < 300) return true;
  if (code < 0) {
    Serial.printf("[http] POST failed: %s\n", HTTPClient::errorToString(code).c_str());
  } else {
    Serial.printf("[http] server returned %d\n", code);
  }
  return false;
}

// Decides whether a reading is due and, if so, sends it.
void maybeReport(uint32_t now) {
  if (WiFi.status() != WL_CONNECTED) return;

  const uint32_t gap = lastSendFailed ? RETRY_INTERVAL_MS : MIN_SEND_INTERVAL_MS;
  if (anyAttempt && now - lastAttemptMs < gap) return;

  const bool ready = sensorReady();
  const char *reason = nullptr;

  if (!bootSent) {
    // Wait for the filter to warm up if the sensor is present; otherwise report it missing.
    if (ready || !magOk) reason = "boot";
  } else if (ready && (!haveLastSent || distance(filtered, lastSent) >= CHANGE_THRESHOLD_UT)) {
    reason = "change";
  } else if (ready && settlePending && reached(now, settleDueMs)) {
    reason = "settled";
  } else if (now - lastSendOkMs >= HEARTBEAT_INTERVAL_MS) {
    reason = "heartbeat";
  }
  if (!reason) return;

  char body[512];
  const int len = buildPayload(body, sizeof(body), reason);
  if (len <= 0 || len >= (int)sizeof(body)) {
    Serial.println("[http] payload too large");
    return;
  }

  anyAttempt = true;
  lastAttemptMs = now;
  seq++;

  if (!postJson(body, len)) {
    lastSendFailed = true;
    return;
  }

  lastSendFailed = false;
  lastSendOkMs = now;
  bootSent = true;
  if (ready) {
    lastSent = filtered;
    haveLastSent = true;
  }
  if (strcmp(reason, "change") == 0) {
    settlePending = true;
    settleDueMs = now + SETTLE_MS;
  } else {
    settlePending = false;
  }
  Serial.printf("[http] sent #%lu (%s)\n", (unsigned long)(seq - 1), reason);
}

// ------------------------------------------------------------------ diagnostics

void printStatus(uint32_t now) {
  if (PRINT_INTERVAL_MS == 0 || now - lastPrintMs < PRINT_INTERVAL_MS) return;
  lastPrintMs = now;
  if (!sensorReady()) return;

  const float m = sqrtf(filtered.x * filtered.x + filtered.y * filtered.y + filtered.z * filtered.z);
  Serial.printf("[mag] x=%8.2f y=%8.2f z=%8.2f |B|=%8.2f uT%s\n", filtered.x, filtered.y, filtered.z, m,
                lastRaw.overflow ? "  OVERFLOW (magnet too close)" : "");
}

}  // namespace

// ------------------------------------------------------------------ arduino

void setup() {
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
  Serial.printf("[boot] server: %s\n", SERVER_URL);

  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN, I2C_FREQ_HZ);
  initSensor(millis());

  WiFi.mode(WIFI_STA);
  WiFi.setHostname(deviceId);
  WiFi.setSleep(false);  // lower latency; the board is assumed to be mains/USB powered
  WiFi.setAutoReconnect(true);
  lastWifiAttemptMs = millis();
  Serial.printf("[wifi] connecting to \"%s\"...\n", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
}

void loop() {
  const uint32_t now = millis();
  sampleSensor(now);
  ensureWifi(now);
  maybeReport(now);
  printStatus(now);
  delay(5);
}
