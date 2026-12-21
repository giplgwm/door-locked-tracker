#pragma once

#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "Missing include/secrets.h - copy include/secrets.example.h to include/secrets.h and fill it in."
#endif

#if !defined(FIREBASE_API_KEY) || !defined(FIREBASE_DB_URL) || !defined(DEVICE_EMAIL) || !defined(DEVICE_PASSWORD)
#error "include/secrets.h is missing the Firebase settings added in firmware 2.0 - see include/secrets.example.h."
#endif

#if !defined(OTA_PASSWORD)
#error "include/secrets.h is missing OTA_PASSWORD (added in firmware 2.6) - see include/secrets.example.h."
#endif
static_assert(sizeof(OTA_PASSWORD) > 8, "OTA_PASSWORD must be at least 8 characters");

#define FIRMWARE_VERSION "2.7.0"

// Device identity. Leave empty to use "door-<last 3 MAC bytes>".
#define DEVICE_ID ""

// ---- I2C wiring (GY-271 SDA/SCL -> these ESP32-S3 GPIOs; VCC -> 3V3, GND -> GND)
#define I2C_SDA_PIN 8
#define I2C_SCL_PIN 9
#define I2C_FREQ_HZ 100000  // 100 kHz is robust on longer wires to a door frame

// ---- Sampling / filtering
#define SAMPLE_INTERVAL_MS 50    // 20 Hz sensor polling
#define FILTER_ALPHA       0.3f  // EMA smoothing, 0..1 (higher = less smoothing)
#define WARMUP_SAMPLES     5     // samples to settle the filter before the first report
#define MAX_READ_FAILURES  10    // consecutive I2C failures before re-initialising sensor
#define SENSOR_RETRY_MS    5000  // how often to retry finding the sensor if it's missing

// ---- Classification (see Classifier.h)
// t = position of the reading along the unlocked(0) -> locked(1) line. Field strength falls
// off with roughly the cube of the distance, so these sit well below the locked reading:
// with the magnet 5.5" away unlocked and 1.5" locked, 0.30 is about 2.2" and 0.15 about 2.7".
// Defaults only: the app can override both via config/thresholds (DESIGN.md 5.2).
#define LOCK_T_HIGH            0.30f  // becomes "locked" above this
#define LOCK_T_LOW             0.15f  // becomes "unlocked" below this
#define T_MIN                  -0.5f  // t below this -> "unknown". No upper limit: past locked is locked.
#define OFF_AXIS_MAX_FRACTION  0.5f   // off-line distance > 0.5 x |L-U| x max(1, t) -> "unknown"
#define DEBOUNCE_MS            500    // a new state must hold this long before it's reported
#define MIN_CAL_SEPARATION_UT  5.0f   // references closer than this are rejected

// ---- Cloud (Firebase Realtime Database)
#define HEARTBEAT_INTERVAL_MS 300000  // lastSeen refresh when nothing changes (5 min)
#define BACKOFF_MIN_MS        2000    // first retry after a Firebase failure...
#define BACKOFF_MAX_MS        300000  // ...doubling per consecutive failure, up to 5 min
#define OP_TIMEOUT_MS         15000   // give up waiting for a request's result
#define LIVE_INTERVAL_MS      250     // live readings rate during calibration (4 Hz)
#define LIVE_SESSION_MS       45000   // a calibration session ends this long after the last nonce bump...
#define LIVE_SESSION_MAX_MS   300000  // ...but is cut off this long after it opened (5 min), whatever the bumps
#define LIVE_COOLDOWN_MS      900000  // after a cut-off, nonce bumps open no session for 15 min
#define FIREBASE_TOKEN_TTL_S  3000    // ID token refresh period (< 3600)

#define CLOUD_CONNECT_GRACE_MS 30000  // Wi-Fi up but Firebase not ready this long -> error
// Wi-Fi up but no successful Firebase result this long -> restart. 3 missed heartbeats plus
// the 5 min back-off cap, so a brief Firebase outage doesn't trigger it (DESIGN.md 5.5).
#define CLOUD_RESTART_AFTER_MS 1200000  // 20 min

// ---- Wi-Fi (DESIGN.md 5.6). The core reconnects on its own; these are the backstops.
#define WIFI_KICK_MS          60000   // while disconnected, nudge with WiFi.reconnect() this often
#define WIFI_RESTART_AFTER_MS 600000  // still no Wi-Fi this long after the drop -> restart (10 min)

// ---- OTA updates (see Ota.h). A new image is confirmed after this long on Wi-Fi...
#define OTA_CONFIRM_AFTER_MS  60000
// ...and rolls back to the previous image if it hasn't been confirmed this long after boot.
#define OTA_ROLLBACK_AFTER_MS 300000

// ---- Status LED: GPIO -> resistor (220-1k) -> LED anode, cathode -> GND. -1 disables.
#define STATUS_LED_PIN        7
#define STATUS_LED_ACTIVE_LOW 0     // 1 if the LED is wired from 3V3 to the pin instead
#define LED_ONLINE_PERIOD_MS  2000  // online: one blip per period
#define LED_BLIP_MS           60    // length of a blip / request flash

// ---- Serial diagnostics (useful when mounting/calibrating). 0 disables.
#define PRINT_INTERVAL_MS 500
