#include "Classifier.h"

#include <math.h>

#include "config.h"

const char *lockStateName(LockState s) {
  switch (s) {
    case LockState::Uncalibrated: return "uncalibrated";
    case LockState::SensorError: return "sensor_error";
    case LockState::Unknown: return "unknown";
    case LockState::Unlocked: return "unlocked";
    case LockState::Locked: return "locked";
  }
  return "unknown";
}

bool Classifier::setReferences(const Vec3 &unlocked, const Vec3 &locked, bool overflowIsLocked) {
  const Vec3 axis{locked.x - unlocked.x, locked.y - unlocked.y, locked.z - unlocked.z};
  const float len2 = axis.x * axis.x + axis.y * axis.y + axis.z * axis.z;
  if (!(len2 >= MIN_CAL_SEPARATION_UT * MIN_CAL_SEPARATION_UT)) {  // also rejects NaN
    clearReferences();
    return false;
  }
  _u = unlocked;
  _axis = axis;
  _axisLen2 = len2;
  _axisLen = sqrtf(len2);
  _overflowIsLocked = overflowIsLocked;
  _calibrated = true;
  // Re-evaluate from scratch with the new references.
  if (_state != LockState::SensorError) _state = LockState::Unknown;
  _candidate = _state;
  return true;
}

bool Classifier::validThresholds(float lockAbove, float unlockBelow) {
  return unlockBelow > 0.0f && unlockBelow < lockAbove && lockAbove < 1.0f;  // false for NaN too
}

bool Classifier::setThresholds(float lockAbove, float unlockBelow) {
  if (!validThresholds(lockAbove, unlockBelow)) return false;
  // No state reset: the next sample is classified against the new values, through the debounce.
  _lockAbove = lockAbove;
  _unlockBelow = unlockBelow;
  return true;
}

void Classifier::clearReferences() {
  _calibrated = false;
  _overflowIsLocked = false;
  if (_state != LockState::SensorError) _state = LockState::Uncalibrated;
  _candidate = _state;
}

LockState Classifier::classify(const Vec3 &v) {
  const Vec3 d{v.x - _u.x, v.y - _u.y, v.z - _u.z};
  const float t = (d.x * _axis.x + d.y * _axis.y + d.z * _axis.z) / _axisLen2;

  // Distance from the U-L line: |d - t*axis|
  const float ox = d.x - t * _axis.x, oy = d.y - t * _axis.y, oz = d.z - t * _axis.z;
  const float offAxis = sqrtf(ox * ox + oy * oy + oz * oz);
  _lastT = t;
  _lastOffAxis = offAxis;

  // Past the locked reference the field keeps growing (roughly with 1/distance³), and any
  // turn of the magnet's direction grows with it, so the off-line tolerance scales with t
  // there. Up to t = 1 it's a fixed fraction of the calibrated separation.
  if (offAxis > OFF_AXIS_MAX_FRACTION * _axisLen * fmaxf(1.0f, t)) return LockState::Unknown;
  // Only a lower limit: a magnet closer than at calibration is more locked, not unknown.
  if (t < T_MIN) return LockState::Unknown;

  // Hysteresis: once locked, stay locked until t drops below the low threshold, and
  // vice versa. From any other state, the middle band counts as unknown.
  if (t > _lockAbove) return LockState::Locked;
  if (t < _unlockBelow) return LockState::Unlocked;
  if (_state == LockState::Locked || _state == LockState::Unlocked) return _state;
  return LockState::Unknown;
}

bool Classifier::report(LockState s) {
  _candidate = s;
  if (_state == s) return false;
  _state = s;
  return true;
}

bool Classifier::update(const Vec3 &v, uint32_t nowMs) {
  if (!_calibrated) return report(LockState::Uncalibrated);
  return consider(classify(v), nowMs);
}

bool Classifier::updateOverflow(uint32_t nowMs) {
  if (!_calibrated) return report(LockState::Uncalibrated);
  // The values of an overflowed sample are meaningless; only the fact of overflow counts.
  return consider(_overflowIsLocked ? LockState::Locked : LockState::Unknown, nowMs);
}

bool Classifier::consider(LockState c, uint32_t nowMs) {
  if (c == _state) {
    _candidate = c;
    return false;
  }
  // Leaving SensorError/Uncalibrated needs no debounce: there's no valid state to protect.
  if (_state == LockState::SensorError || _state == LockState::Uncalibrated) return report(c);

  if (c != _candidate) {
    _candidate = c;
    _candidateSinceMs = nowMs;
    return false;
  }
  if (nowMs - _candidateSinceMs >= DEBOUNCE_MS) return report(c);
  return false;
}

bool Classifier::setSensorError() { return report(LockState::SensorError); }
