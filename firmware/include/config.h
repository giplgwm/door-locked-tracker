#pragma once

#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "Missing include/secrets.h - copy include/secrets.example.h to include/secrets.h and fill it in."
#endif

#if !defined(FIREBASE_API_KEY) || !defined(FIREBASE_DB_URL) || !defined(DEVICE_EMAIL) || !defined(DEVICE_PASSWORD)
#error "include/secrets.h is missing the Firebase settings added in firmware 2.0 - see include/secrets.example.h."
#endif

#define FIRMWARE_VERSION "2.0.0"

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
// t = position of the reading along the unlocked(0) -> locked(1) line.
#define LOCK_T_HIGH            0.65f  // becomes "locked" above this
#define LOCK_T_LOW             0.35f  // becomes "unlocked" below this
#define T_OUT_OF_RANGE_MARGIN  0.5f   // t < -0.5 or t > 1.5 -> "unknown"
#define OFF_AXIS_MAX_FRACTION  0.5f   // off-line distance > 0.5 x |L-U| -> "unknown"
#define DEBOUNCE_MS            500    // a new state must hold this long before it's reported
#define MIN_CAL_SEPARATION_UT  5.0f   // references closer than this are rejected

// ---- Cloud (Firebase Realtime Database)
#define HEARTBEAT_INTERVAL_MS 300000  // lastSeen refresh when nothing changes (5 min)
#define RETRY_INTERVAL_MS     2000    // back-off after a failed write
#define OP_TIMEOUT_MS         15000   // give up waiting for a request's result
#define LIVE_INTERVAL_MS      250     // live readings rate during calibration (4 Hz)
#define LIVE_SESSION_MS       45000   // a calibration session ends this long after the last nonce bump
#define FIREBASE_TOKEN_TTL_S  3000    // ID token refresh period (< 3600)

// ---- Wi-Fi
#define WIFI_RETRY_MS 10000

// ---- Serial diagnostics (useful when mounting/calibrating). 0 disables.
#define PRINT_INTERVAL_MS 500
