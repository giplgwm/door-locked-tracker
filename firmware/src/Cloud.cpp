#include "Cloud.h"

#include <FirebaseClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include "config.h"

namespace cloud {
namespace {

// wrap-safe "has `deadline` passed"
bool reached(uint32_t now, uint32_t deadline) { return (int32_t)(now - deadline) >= 0; }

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

// One request at a time on aClient, so results are easy to attribute and nothing piles up.
enum class Op : uint8_t { None, State, Config, Heartbeat, Live };
Op inFlight = Op::None;
String inFlightUid;
uint32_t inFlightSinceMs = 0;
uint32_t opCounter = 0;

// state
bool statePending = false;
LockState desiredState = LockState::Uncalibrated;
LockState sentState = LockState::Uncalibrated;
uint32_t stateRetryAtMs = 0;

// config
uint32_t configGen = 0;     // bumped by every stream event
uint32_t configDoneGen = 0; // generation covered by the last successful fetch
uint32_t configFetchGen = 0;
uint32_t configRetryAtMs = 0;

// heartbeat
uint32_t nextHeartbeatMs = 0;

// live
bool haveNonce = false;
uint32_t lastNonce = 0;
bool liveOn = false;
uint32_t liveUntilMs = 0;
uint32_t lastLiveMs = 0;
bool haveLive = false;
Vec3 latestLive{};

// health (for link())
bool lastResultError = false;
uint32_t okResults = 0;
bool wifiWasUp = false;
uint32_t lastReadyMs = 0;  // last time ready() was true, or Wi-Fi came up

void onResult(AsyncResult &r);

bool startOp(Op op, const char *name, uint32_t now) {
  inFlight = op;
  inFlightUid = String(name) + "#" + String(++opCounter);
  inFlightSinceMs = now;
  return true;
}

void finishOp(bool ok) {
  const uint32_t now = millis();
  switch (inFlight) {
    case Op::State:
      if (ok) {
        if (desiredState == sentState) statePending = false;
        nextHeartbeatMs = now + HEARTBEAT_INTERVAL_MS;  // the state write also set lastSeen
        Serial.printf("[cloud] state -> %s\n", lockStateName(sentState));
      } else {
        stateRetryAtMs = now + RETRY_INTERVAL_MS;
      }
      break;
    case Op::Config:
      if (ok) configDoneGen = configFetchGen;
      else configRetryAtMs = now + RETRY_INTERVAL_MS;
      break;
    case Op::Heartbeat:
      nextHeartbeatMs = now + (ok ? HEARTBEAT_INTERVAL_MS : RETRY_INTERVAL_MS);
      break;
    case Op::Live:
    case Op::None:
      break;
  }
  inFlight = Op::None;
  inFlightUid = "";
}

void onResult(AsyncResult &r) {
  if (!r.isResult()) return;
  const String uid = r.uid();

  if (r.isError()) {
    lastResultError = true;
    Serial.printf("[cloud] %s: error %d %s\n", uid.c_str(), r.error().code(), r.error().message().c_str());
    if (inFlight != Op::None && uid == inFlightUid) finishOp(false);
    return;  // stream and auth errors are retried by the library itself
  }
  if (!r.available()) return;

  if (uid == "stream") {
    RealtimeDatabaseResult &s = r.to<RealtimeDatabaseResult>();
    if (s.isStream()) {
      const String ev = s.event();
      if (ev == "cancel" || ev == "auth_revoked") {
        lastResultError = true;
        Serial.printf("[cloud] stream %s (check database rules / allowedUsers)\n", ev.c_str());
        return;
      }
      configGen++;  // re-fetch the whole node rather than merge partial events
    }
    lastResultError = false;
    okResults++;
    return;
  }

  lastResultError = false;
  okResults++;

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
  // Starting before sign-in finishes is fine: the library reconnects once authenticated.
  db.get(streamClient, basePath + "/config", onResult, true, "stream");
  Serial.println("[cloud] started");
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
  char json[96];
  snprintf(json, sizeof(json), "{\"x\":%.2f,\"y\":%.2f,\"z\":%.2f}", latestLive.x, latestLive.y, latestLive.z);
  startOp(Op::Live, "live", now);
  db.set<object_t>(aClient, basePath + "/live", object_t(String(json)), onResult, inFlightUid);
}

}  // namespace

void begin(const char *deviceId, ConfigHandler onConfig) {
  basePath = String("/devices/") + deviceId;
  configHandler = onConfig;
}

bool ready() { return started && WiFi.status() == WL_CONNECTED && app.ready(); }

Link link(uint32_t now) {
  if (WiFi.status() != WL_CONNECTED) return Link::NoWifi;
  if (lastResultError) return Link::Error;
  if (ready()) return Link::Online;
  return now - lastReadyMs >= CLOUD_CONNECT_GRACE_MS ? Link::Error : Link::Connecting;
}

uint32_t okCount() { return okResults; }

void publishState(LockState s) {
  desiredState = s;
  statePending = true;
  stateRetryAtMs = millis();  // send as soon as possible
}

void noteLiveNonce(uint32_t nonce, uint32_t now) {
  if (haveNonce && nonce != lastNonce) {
    if (!liveOn) Serial.println("[cloud] calibration session opened");
    liveOn = true;
    liveUntilMs = now + LIVE_SESSION_MS;
  }
  haveNonce = true;
  lastNonce = nonce;
}

bool liveActive(uint32_t now) {
  if (liveOn && reached(now, liveUntilMs)) {
    liveOn = false;
    Serial.println("[cloud] calibration session closed");
  }
  return liveOn;
}

void offerLive(const Vec3 &v) {
  latestLive = v;
  haveLive = true;
}

void loop(uint32_t now) {
  const bool wifiUp = WiFi.status() == WL_CONNECTED;
  if (wifiUp != wifiWasUp) {
    wifiWasUp = wifiUp;
    if (wifiUp) {
      // Errors from requests cut off by the drop say nothing about Firebase itself.
      lastResultError = false;
      lastReadyMs = now;
    }
  }

  if (!started) {
    if (WiFi.status() != WL_CONNECTED) return;
    start();
  }
  app.loop();
  if (!ready()) return;
  lastReadyMs = now;

  if (inFlight != Op::None) {
    if (now - inFlightSinceMs < OP_TIMEOUT_MS) return;
    Serial.printf("[cloud] %s timed out\n", inFlightUid.c_str());
    finishOp(false);
  }

  // Priority: state > config > live > heartbeat.
  if (statePending && reached(now, stateRetryAtMs)) {
    sendState(now);
  } else if (configGen != configDoneGen && reached(now, configRetryAtMs)) {
    fetchConfig(now);
  } else if (liveActive(now) && haveLive && now - lastLiveMs >= LIVE_INTERVAL_MS) {
    sendLive(now);
  } else if (reached(now, nextHeartbeatMs)) {
    sendHeartbeat(now);
  }
}

}  // namespace cloud
