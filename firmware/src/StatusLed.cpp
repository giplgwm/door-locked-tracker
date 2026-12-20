#include "StatusLed.h"

#include <Ticker.h>

#include "config.h"

namespace statusled {
namespace {

constexpr uint32_t TICK_MS = 20;

Ticker ticker;
int ledPin = -1;
bool ledActiveLow = false;
bool ledOn = false;

// Written by the main loop, read by the timer callback. Single-byte writes, so no lock.
volatile Pattern pattern = Pattern::Off;
volatile bool flashRequested = false;

uint32_t flashUntilMs = 0;  // timer callback only

bool patternLevel(Pattern p, uint32_t now) {
  switch (p) {
    case Pattern::Online:
      return now % LED_ONLINE_PERIOD_MS < LED_BLIP_MS;
    case Pattern::Offline:
      return now % 1000 < 500;
    case Pattern::Error:
      return now % 200 < 100;
    case Pattern::Updating:
      return true;
    case Pattern::Off:
      break;
  }
  return false;
}

void write(bool on) {
  if (on == ledOn) return;
  ledOn = on;
  digitalWrite(ledPin, (on != ledActiveLow) ? HIGH : LOW);
}

void tick() {
  const uint32_t now = millis();
  const Pattern p = pattern;
  if (flashRequested) {
    flashRequested = false;
    flashUntilMs = now + LED_BLIP_MS;
  }
  const bool flashing = p == Pattern::Online && (int32_t)(flashUntilMs - now) > 0;
  write(patternLevel(p, now) || flashing);
}

}  // namespace

void begin(int pin, bool activeLow) {
  if (pin < 0) return;
  ledPin = pin;
  ledActiveLow = activeLow;
  pinMode(ledPin, OUTPUT);
  ledOn = true;  // force the first write
  write(false);
  ticker.attach_ms(TICK_MS, tick);
}

void set(Pattern p) { pattern = p; }

void flash() { flashRequested = true; }

const char *patternName(Pattern p) {
  switch (p) {
    case Pattern::Online:
      return "online";
    case Pattern::Offline:
      return "offline";
    case Pattern::Error:
      return "error";
    case Pattern::Updating:
      return "updating";
    case Pattern::Off:
      break;
  }
  return "off";
}

}  // namespace statusled
