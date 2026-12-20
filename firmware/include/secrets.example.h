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
