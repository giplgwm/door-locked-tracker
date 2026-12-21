#include "Cloud.h"

#include <FirebaseClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include "config.h"

namespace cloud {
namespace {

// wrap-safe "has `deadline` passed"
bool reached(uint32_t now, uint32_t deadline) { return (int32_t)(now - deadline) >= 0; }

// Exponential back-off: BACKOFF_MIN_MS after the first failure, doubling with each
// consecutive one up to BACKOFF_MAX_MS. A success (or a Wi-Fi reconnect) resets it.
// See DESIGN.md section 5.5.
struct Backoff {
  uint32_t delayMs = 0;  // 0 = no failure since the last success
  uint32_t untilMs = 0;

  uint32_t fail(uint32_t now) {
    delayMs = delayMs == 0 ? BACKOFF_MIN_MS : (delayMs >= BACKOFF_MAX_MS / 2 ? BACKOFF_MAX_MS : delayMs * 2);
    untilMs = now + delayMs;
    return delayMs;
  }
  void reset() { delayMs = 0; }
  bool waiting(uint32_t now) const { return delayMs != 0 && !reached(now, untilMs); }
};

// Two TLS connections: the SSE stream holds one open permanently, the other carries
// sign-in and all writes/reads.
WiFiClientSecure sslClient, streamSslClient;
AsyncClientClass aClient(sslClient), streamClient(streamSslClient);
UserAuth userAuth(FIREBASE_API_KEY, DEVICE_EMAIL, DEVICE_PASSWORD, FIREBASE_TOKEN_TTL_S);
FirebaseApp app;
RealtimeDatabase db;

String basePath;
ConfigHandler configHandler = nullptr;
bool started = false;

// Sign-in, the config stream and our own requests each back off independently: they fail
// for different reasons (password vs. rules vs. network) and recover at different times.
Backoff authBackoff, streamBackoff, requestBackoff;

// One request at a time on aClient, so results are easy to attribute and nothing piles up.
enum class Op : uint8_t { None, State, Config, Heartbeat, Live };
Op inFlight = Op::None;
String inFlightUid;
uint32_t inFlightSinceMs = 0;
uint32_t opCounter = 0;

// stream
bool streamRunning = false;
bool streamFailed = false;  // set in onResult, handled in loop() outside the library's call

// state
bool statePending = false;
LockState desiredState = LockState::Uncalibrated;
LockState sentState = LockState::Uncalibrated;

// config
uint32_t configGen = 0;     // bumped by every stream event
uint32_t configDoneGen = 0; // generation covered by the last successful fetch
uint32_t configFetchGen = 0;

// heartbeat
uint32_t nextHeartbeatMs = 0;

// live (calibration sessions; DESIGN.md section 5.4)
bool haveNonce = false;
uint32_t lastNonce = 0;
bool liveOn = false;
uint32_t liveOpenedMs = 0;
uint32_t liveUntilMs = 0;
bool liveCapped = false;   // liveUntilMs is the hard cap, not 45 s after the latest bump
bool coolingDown = false;  // a session was cut off; bumps open nothing until cooldownUntilMs
uint32_t cooldownUntilMs = 0;
uint32_t lastLiveMs = 0;
bool haveLive = false;
Vec3 latestLive{};
bool liveOverflow = false;  // any offered sample overflowed since the last send

// health (for link())
bool lastResultError = false;
uint32_t okResults = 0;
bool wifiWasUp = false;
uint32_t lastReadyMs = 0;  // last time ready() was true, or Wi-Fi came up
uint32_t lastOkMs = 0;     // last successful result, or Wi-Fi came up (for stalled())

void onResult(AsyncResult &r);

void startOp(Op op, const char *name, uint32_t now) {
  inFlight = op;
  inFlightUid = String(name) + "#" + String(++opCounter);
  inFlightSinceMs = now;
}

void finishOp(bool ok) {
  const uint32_t now = millis();
  switch (inFlight) {
    case Op::State:
      if (ok) {
        if (desiredState == sentState) statePending = false;
        nextHeartbeatMs = now + HEARTBEAT_INTERVAL_MS;  // the state write also set lastSeen
        Serial.printf("[cloud] state -> %s\n", lockStateName(sentState));
      }
      break;
    case Op::Config:
      if (ok) configDoneGen = configFetchGen;
      break;
    case Op::Heartbeat:
      if (ok) nextHeartbeatMs = now + HEARTBEAT_INTERVAL_MS;
      break;
    case Op::Live:
    case Op::None:
      break;
  }
  // A failed state/config/heartbeat stays due and is retried once the back-off expires.
  if (ok) {
    requestBackoff.reset();
  } else {
    const uint32_t d = requestBackoff.fail(now);
    Serial.printf("[cloud] %s failed, next request in %lu s\n", inFlightUid.c_str(), (unsigned long)(d / 1000));
  }
  inFlight = Op::None;
  inFlightUid = "";
}

// The library hands over a response body as data *before* it reports the HTTP status, so a
// rejected request first arrives as an "available" result, then as an error. Seen on
// hardware: the payload is RTDB's error message as bare text ("Permission denied"). A real
// RTDB reply is always JSON, so a payload that isn't, or that is RTDB's raw error object
// ({"error" : "..."}), is not a success; the error result that follows does the failure
// handling.
bool isErrorPayload(const char *p) {
  while (isspace((unsigned char)*p)) p++;
  if (*p == '{') {
    p++;
    while (isspace((unsigned char)*p)) p++;
    return strncmp(p, "\"error\"", 7) == 0;
  }
  if (*p == '[' || *p == '"' || *p == '-' || isdigit((unsigned char)*p)) return false;
  return strncmp(p, "null", 4) != 0 && strncmp(p, "true", 4) != 0 && strncmp(p, "false", 5) != 0;
}

// A stream event's payload is the raw SSE text ("event: put\ndata: {...}"), not JSON, so
// isErrorPayload() would reject it. (It did in 2.2: every stream event was dropped, and
// config changes never reached the device.) A rejected stream request is a plain HTTP
// error reply, not SSE, so it still goes through isErrorPayload().
bool isSseEvent(const char *p) {
  while (isspace((unsigned char)*p)) p++;
  return strncmp(p, "event:", 6) == 0;
}

void onAuthFailed() {
  lastResultError = true;
  if (authBackoff.waiting(millis())) return;  // one failure can arrive as both an event and an error
  const uint32_t d = authBackoff.fail(millis());
  Serial.printf("[cloud] sign-in failed, retrying in %lu s (check DEVICE_EMAIL / DEVICE_PASSWORD)\n",
                (unsigned long)(d / 1000));
}

void onResult(AsyncResult &r) {
  if (!r.isResult()) return;
  const String uid = r.uid();

  if (uid == "auth" && r.isEvent() && r.appEvent().code() == auth_event_error) {
    onAuthFailed();
    return;
  }

  if (r.isError()) {
    lastResultError = true;
    Serial.printf("[cloud] %s: error %d %s\n", uid.c_str(), r.error().code(), r.error().message().c_str());
    if (uid == "auth") onAuthFailed();
    else if (uid == "stream") streamFailed = true;
    else if (inFlight != Op::None && uid == inFlightUid) finishOp(false);
    return;
  }
  if (!r.available()) return;
  if (!(uid == "stream" && isSseEvent(r.c_str())) && isErrorPayload(r.c_str())) return;

  if (uid == "stream") {
    RealtimeDatabaseResult &s = r.to<RealtimeDatabaseResult>();
    if (s.isStream()) {
      const String ev = s.event();
      if (ev == "cancel" || ev == "auth_revoked") {
        lastResultError = true;
        streamFailed = true;
        Serial.printf("[cloud] stream %s (check database rules / allowedUsers)\n", ev.c_str());
        return;
      }
      configGen++;  // re-fetch the whole node rather than merge partial events
    }
    streamBackoff.reset();
    lastResultError = false;
    okResults++;
    lastOkMs = millis();
    return;
  }

  lastResultError = false;
  okResults++;
  lastOkMs = millis();

  if (inFlight == Op::None || uid != inFlightUid) return;
  if (inFlight == Op::Config && configHandler) configHandler(r.c_str());
  finishOp(true);
}

void start() {
  started = true;
  // Verify Google's certificate against the CA bundle built into the Arduino core.
  sslClient.useBuiltinCACertBundle();
  streamSslClient.useBuiltinCACertBundle();

  initializeApp(aClient, app, getAuth(userAuth), onResult, "auth");
  app.getApp<RealtimeDatabase>(db);
  db.url(FIREBASE_DB_URL);

  // keep-alive events are left out on purpose: they'd trigger a config fetch every 30 s.
  streamClient.setSSEFilters("get,put,patch,cancel,auth_revoked");
  Serial.println("[cloud] started");
}

void startStream() {
  streamRunning = true;
  db.get(streamClient, basePath + "/config", onResult, true, "stream");
}

// The library re-sends a rejected stream request on its next loop, which on a 401 means
// about 5 requests a second, forever. So on any stream failure we cancel the request
// ourselves and re-subscribe after the back-off.
void handleStreamFailure(uint32_t now) {
  if (!streamFailed) return;
  streamFailed = false;
  if (!streamRunning) return;
  streamClient.stopAsync("stream");
  streamRunning = false;
  const uint32_t d = streamBackoff.fail(now);
  Serial.printf("[cloud] stream stopped, re-subscribing in %lu s\n", (unsigned long)(d / 1000));
}

void sendState(uint32_t now) {
  sentState = desiredState;
  char json[192];
  snprintf(json, sizeof(json),
           "{\"state\":{\"lock\":\"%s\",\"since\":{\".sv\":\"timestamp\"},\"firmware\":\"%s\"},"
           "\"lastSeen\":{\".sv\":\"timestamp\"}}",
           lockStateName(sentState), FIRMWARE_VERSION);
  startOp(Op::State, "state", now);
  db.update<object_t>(aClient, basePath, object_t(String(json)), onResult, inFlightUid);
}

void fetchConfig(uint32_t now) {
  configFetchGen = configGen;
  startOp(Op::Config, "config", now);
  db.get(aClient, basePath + "/config", onResult, false, inFlightUid);
}

void sendHeartbeat(uint32_t now) {
  startOp(Op::Heartbeat, "heartbeat", now);
  db.set<object_t>(aClient, basePath + "/lastSeen", object_t(String("{\".sv\":\"timestamp\"}")), onResult,
                   inFlightUid);
}

void sendLive(uint32_t now) {
  lastLiveMs = now;
  char json[112];
  snprintf(json, sizeof(json), "{\"x\":%.2f,\"y\":%.2f,\"z\":%.2f,\"overflow\":%s}", latestLive.x, latestLive.y,
           latestLive.z, liveOverflow ? "true" : "false");
  liveOverflow = false;  // sticky between sends, so a brief overflow isn't missed by the app
  startOp(Op::Live, "live", now);
  db.set<object_t>(aClient, basePath + "/live", object_t(String(json)), onResult, inFlightUid);
}

unsigned long secs(uint32_t ms) { return (unsigned long)((ms + 999) / 1000); }

// Ends a session whose time is up, and a cooldown whose time is up. A session that ran
// into LIVE_SESSION_MAX_MS starts a cooldown, so a trigger that keeps bumping the nonce
// gets at most 5 min on, 15 min off (DESIGN.md section 5.9). Times are taken from the
// deadlines, not from `now`, so a late call (e.g. while offline) doesn't stretch them.
void tickLive(uint32_t now) {
  if (liveOn && reached(now, liveUntilMs)) {
    liveOn = false;
    if (liveCapped) {
      coolingDown = true;
      cooldownUntilMs = liveUntilMs + LIVE_COOLDOWN_MS;
      Serial.printf("[cloud] calibration session cut off: open for the %lu s limit; "
                    "new sessions blocked for %lu s\n",
                    secs(LIVE_SESSION_MAX_MS), secs(cooldownUntilMs - now));
    } else {
      Serial.printf("[cloud] calibration session closed (%lu s since the last request)\n",
                    secs(LIVE_SESSION_MS));
    }
  }
  if (coolingDown && reached(now, cooldownUntilMs)) {
    coolingDown = false;
    Serial.println("[cloud] calibration cooldown over: the next nonce change opens a session");
  }
}

}  // namespace

void begin(const char *deviceId, ConfigHandler onConfig) {
  basePath = String("/devices/") + deviceId;
  configHandler = onConfig;
}

// app.ready() also drives the sign-in state machine, so it isn't called during a sign-in
// back-off: that would let the library retry on its own 5 s schedule.
bool ready() {
  return started && WiFi.status() == WL_CONNECTED && !authBackoff.waiting(millis()) && app.ready();
}

Link link(uint32_t now) {
  if (WiFi.status() != WL_CONNECTED) return Link::NoWifi;
  if (lastResultError) return Link::Error;
  if (ready()) return Link::Online;
  return now - lastReadyMs >= CLOUD_CONNECT_GRACE_MS ? Link::Error : Link::Connecting;
}

uint32_t okCount() { return okResults; }

bool stalled(uint32_t now) {
  return started && WiFi.status() == WL_CONNECTED && now - lastOkMs >= CLOUD_RESTART_AFTER_MS;
}

void publishState(LockState s) {
  desiredState = s;
  statePending = true;  // sent at the next opportunity (after any back-off)
}

void noteLiveNonce(uint32_t nonce, uint32_t now) {
  tickLive(now);
  if (haveNonce && nonce != lastNonce) {
    if (coolingDown) {
      Serial.printf("[cloud] calibration nonce ignored: cooling down after a cut-off, sessions can reopen in %lu s\n",
                    secs(cooldownUntilMs - now));
    } else {
      const bool opening = !liveOn;
      if (opening) liveOpenedMs = now;
      const uint32_t capMs = liveOpenedMs + LIVE_SESSION_MAX_MS;
      liveCapped = reached(now + LIVE_SESSION_MS, capMs);
      liveUntilMs = liveCapped ? capMs : now + LIVE_SESSION_MS;
      liveOn = true;
      Serial.printf("[cloud] calibration session %s: ends in %lu s%s\n", opening ? "opened" : "extended",
                    secs(liveUntilMs - now), liveCapped ? " (at the session limit)" : "");
    }
  }
  haveNonce = true;
  lastNonce = nonce;
}

bool liveActive(uint32_t now) {
  tickLive(now);
  return liveOn;
}

void offerLive(const Vec3 &v, bool overflow) {
  latestLive = v;
  haveLive = true;
  if (liveOn) liveOverflow |= overflow;  // only during a session, so a new one starts clean
}

void loop(uint32_t now) {
  const bool wifiUp = WiFi.status() == WL_CONNECTED;
  if (wifiUp != wifiWasUp) {
    wifiWasUp = wifiUp;
    if (wifiUp) {
      // Failures cut off by the drop say nothing about Firebase itself: start fresh.
      lastResultError = false;
      lastReadyMs = now;
      lastOkMs = now;  // time without Wi-Fi counts towards the Wi-Fi limit, not this one
      authBackoff.reset();
      streamBackoff.reset();
      requestBackoff.reset();
    }
  }

  tickLive(now);  // so cut-offs and cooldown ends are logged on time, online or not

  if (!started) {
    if (!wifiUp) return;
    start();
  }
  if (authBackoff.waiting(now)) return;  // app.loop() would retry sign-in
  app.loop();
  handleStreamFailure(now);
  if (!ready()) return;
  lastReadyMs = now;
  authBackoff.reset();

  if (!streamRunning && !streamBackoff.waiting(now)) startStream();

  if (inFlight != Op::None) {
    if (now - inFlightSinceMs < OP_TIMEOUT_MS) return;
    Serial.printf("[cloud] %s timed out\n", inFlightUid.c_str());
    lastResultError = true;  // otherwise a stuck connection would leave the LED on "online"
    finishOp(false);
  }
  if (requestBackoff.waiting(now)) return;

  // Priority: state > config > live > heartbeat.
  if (statePending) {
    sendState(now);
  } else if (configGen != configDoneGen) {
    fetchConfig(now);
  } else if (liveActive(now) && haveLive && now - lastLiveMs >= LIVE_INTERVAL_MS) {
    sendLive(now);
  } else if (reached(now, nextHeartbeatMs)) {
    sendHeartbeat(now);
  }
}

}  // namespace cloud
