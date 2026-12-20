// Copy this file to include/secrets.h and fill in your values.
// secrets.h is git-ignored so your passwords never get committed.
#pragma once

#define WIFI_SSID     "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"

// Firebase project settings (Firebase console > Project settings > General > Web API key).
#define FIREBASE_API_KEY "AIza..."
// Realtime Database URL, shown at the top of the Realtime Database page.
#define FIREBASE_DB_URL  "https://your-project-default-rtdb.europe-west1.firebasedatabase.app"

// The device's own Firebase Auth account (Authentication > Users > Add user).
// Its UID must be listed under /allowedUsers in the database, see firebase/README.md.
#define DEVICE_EMAIL    "door-sensor@example.com"
#define DEVICE_PASSWORD "a-long-random-password"

// Over-the-air updates on the local network (firmware 2.6+). Anyone on your Wi-Fi who knows
// this can flash the device, so make it long and random (at least 8 characters; avoid
// quotes and backslashes). `pio run -e ota -t upload` reads it from here too.
#define OTA_PASSWORD "another-long-random-password"
// Optional: where `pio run -e ota -t upload` sends the update when no --upload-port is
// given. The device's mDNS name is its ID (see the serial log or /devices in the
// database) plus ".local"; an IP address works too.
// #define OTA_UPLOAD_PORT "door-a1b2c3.local"
