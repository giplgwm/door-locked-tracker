#pragma once

#include <Arduino.h>

// One status LED, driven from an esp_timer (Ticker) so it keeps blinking while the main
// loop is blocked, e.g. during a TLS handshake. See DESIGN.md section 5.8.
//
//   Online   short blip every 2 s, plus an extra flash for each successful Firebase request
//   Offline  slow blink, 1 Hz: on, but no Wi-Fi yet / Firebase not connected yet
//   Error    fast blink, 5 Hz: Firebase rejecting us, sign-in failing, or sensor lost
//   Updating steady on: receiving a firmware update over the air
namespace statusled {

enum class Pattern : uint8_t { Off, Online, Offline, Error, Updating };

void begin(int pin, bool activeLow);  // pin < 0 disables the LED
void set(Pattern p);
const char *patternName(Pattern p);
void flash();  // one short extra flash; only shown while Online

}  // namespace statusled
