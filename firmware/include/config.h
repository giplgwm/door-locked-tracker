#pragma once

#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "Missing include/secrets.h - copy include/secrets.example.h to include/secrets.h and fill it in."
#endif

#define FIRMWARE_VERSION "1.0.0"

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

// ---- Reporting
// A reading is POSTed when:
//   - the filtered field moves >= CHANGE_THRESHOLD_UT from the last value sent ("change")
//   - SETTLE_MS after the last change post, so the server gets the resting value ("settled")
//   - nothing has been sent for HEARTBEAT_INTERVAL_MS ("heartbeat")
//   - on boot ("boot")
// Earth's field is ~25-65 uT; a magnet on the latch typically moves it by hundreds.
#define CHANGE_THRESHOLD_UT   15.0f
#define SETTLE_MS             1000
#define HEARTBEAT_INTERVAL_MS 10000
#define MIN_SEND_INTERVAL_MS  250   // rate limit while the latch is turning
#define RETRY_INTERVAL_MS     2000  // back-off after a failed POST
#define HTTP_TIMEOUT_MS       2000

// ---- Wi-Fi
#define WIFI_RETRY_MS 10000

// ---- Serial diagnostics (useful when mounting/calibrating). 0 disables.
#define PRINT_INTERVAL_MS 500
