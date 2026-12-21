#pragma once

#include <Arduino.h>

#include "Classifier.h"

// Talks to Firebase Realtime Database over HTTPS (FirebaseClient library).
//
// Layout under /devices/<deviceId>/  (see DESIGN.md section 6):
//   state     {lock, since, firmware}  written by the device on every state change
//   lastSeen  server timestamp         written with every state write and every heartbeat
//   live      {x, y, z}                written ~4 Hz, only while a calibration session is open
//   config    {calibration, liveNonce} written by the app, streamed by the device
//
// Writes are "latest value wins": publishState() records the desired value and loop()
// retries until it's written. Nothing is queued or replayed.
namespace cloud {

// Called with the full JSON of /config ("null" if absent) whenever it may have changed,
// including once after every (re)connect.
using ConfigHandler = void (*)(const char *json);

void begin(const char *deviceId, ConfigHandler onConfig);
void loop(uint32_t now);

bool ready();  // signed in and Wi-Fi up

// Overall link health, for the status LED.
//   NoWifi      Wi-Fi not connected
//   Connecting  Wi-Fi up, Firebase not ready yet (for less than CLOUD_CONNECT_GRACE_MS)
//   Online      Firebase ready and the latest result was a success
//   Error       the latest Firebase result was an error (rejected, sign-in failed, stream
//               cancelled), or Firebase hasn't become ready within the grace period
enum class Link : uint8_t { NoWifi, Connecting, Online, Error };
Link link(uint32_t now);
// Counts successful Firebase results (writes, reads, stream events). Changes = traffic.
uint32_t okCount();
// True when Wi-Fi is up but nothing has succeeded for CLOUD_RESTART_AFTER_MS: whatever is
// wrong (a wedged connection, a library state we can't reach) hasn't cleared on its own, and
// the caller restarts the device (DESIGN.md 5.5).
bool stalled(uint32_t now);

void publishState(LockState s);

// The app bumps config/liveNonce to open or extend a calibration session. The first nonce
// seen after boot is only remembered, so a reboot doesn't reopen an old session. A session
// is cut off LIVE_SESSION_MAX_MS after it opened, however often it's bumped, and then no
// session opens for LIVE_COOLDOWN_MS (DESIGN.md sections 5.4 and 5.9).
void noteLiveNonce(uint32_t nonce, uint32_t now);
bool liveActive(uint32_t now);
// Remembers the latest smoothed reading; it's sent if a session is open and one is due.
// `overflow`: this sample overflowed the sensor's range (v is then the last in-range
// smoothed value). Sent as live.overflow, true if any sample since the last send overflowed.
void offerLive(const Vec3 &v, bool overflow);

}  // namespace cloud
