#pragma once

#include <Arduino.h>

#include "config.h"

struct Vec3 {
  float x, y, z;
};

enum class LockState : uint8_t {
  Uncalibrated,  // no valid locked/unlocked references yet
  SensorError,   // magnetometer missing or failing
  Unknown,       // field is far from both references (magnet fell off, lock half-turned...)
  Unlocked,
  Locked,
};

// Name used in the database ("locked", "unlocked", ...).
const char *lockStateName(LockState s);

// Turns smoothed field vectors into a debounced locked/unlocked state.
//
// The reading is projected onto the line from the unlocked reference U to the locked
// reference L:  t = (v-U)·(L-U) / |L-U|²   (t=0 at unlocked, t=1 at locked).
// Hysteresis on t stops flapping near the middle, the off-axis distance catches readings
// that match neither position, and a state must hold for DEBOUNCE_MS before it's reported.
// Readings past the locked reference (t > 1, magnet closer than at calibration) are locked.
class Classifier {
 public:
  // Returns false (and stays uncalibrated) if the references are too close together.
  // overflowIsLocked: the unlocked reference was captured without the sensor overflowing, so
  // an overflowing reading can only mean the magnet is closer than that: locked.
  bool setReferences(const Vec3 &unlocked, const Vec3 &locked, bool overflowIsLocked);
  void clearReferences();
  bool calibrated() const { return _calibrated; }
  bool overflowIsLocked() const { return _overflowIsLocked; }

  // Locked above lockAbove, unlocked below unlockBelow. Returns false (and keeps the current
  // thresholds) unless 0 < unlockBelow < lockAbove < 1.
  static bool validThresholds(float lockAbove, float unlockBelow);
  bool setThresholds(float lockAbove, float unlockBelow);
  float lockAbove() const { return _lockAbove; }
  float unlockBelow() const { return _unlockBelow; }

  // Feed one smoothed sample. Returns true when the reported state changes.
  bool update(const Vec3 &v, uint32_t nowMs);

  // Feed one sample that overflowed the sensor's range: locked if overflowIsLocked, else
  // unknown, through the same debounce. Returns true when the reported state changes.
  bool updateOverflow(uint32_t nowMs);

  // Reports SensorError immediately (no debounce). Returns true if the state changed.
  bool setSensorError();

  LockState state() const { return _state; }
  float lastT() const { return _lastT; }
  float lastOffAxis() const { return _lastOffAxis; }

 private:
  LockState classify(const Vec3 &v);
  bool consider(LockState c, uint32_t nowMs);  // debounce a classification
  bool report(LockState s);

  bool _calibrated = false;
  bool _overflowIsLocked = false;
  Vec3 _u{}, _axis{};  // axis = L - U
  float _axisLen2 = 0, _axisLen = 0;
  float _lockAbove = LOCK_T_HIGH, _unlockBelow = LOCK_T_LOW;

  LockState _state = LockState::Uncalibrated;
  LockState _candidate = LockState::Uncalibrated;
  uint32_t _candidateSinceMs = 0;
  float _lastT = 0, _lastOffAxis = 0;
};
