#pragma once

#include <Arduino.h>
#include <Wire.h>

// Boards sold as "GY-271" ship with one of three chips. They have different
// addresses and register maps, so we probe the bus and adapt.
enum class MagChip : uint8_t {
  None,
  QMC5883L,  // 0x0D - most common on current GY-271 boards
  QMC5883P,  // 0x2C - newer replacement for the QMC5883L
  HMC5883L,  // 0x1E - original Honeywell part (now rare / often counterfeit)
};

struct MagReading {
  int16_t rawX, rawY, rawZ;  // raw ADC counts
  float x, y, z;             // microtesla
  bool overflow;             // field exceeded the configured range (magnet too close)
};

class Magnetometer {
 public:
  // Wire must already be started. Returns true if a supported chip was found and configured.
  bool begin(TwoWire &wire);
  bool read(MagReading &out);

  MagChip chip() const { return _chip; }
  const char *chipName() const;
  uint8_t address() const { return _addr; }

 private:
  bool ack(uint8_t addr);
  bool writeReg(uint8_t reg, uint8_t val);
  bool readRegs(uint8_t reg, uint8_t *buf, uint8_t len);

  bool initQmc5883l();
  bool initQmc5883p();
  bool initHmc5883l();

  TwoWire *_wire = nullptr;
  MagChip _chip = MagChip::None;
  uint8_t _addr = 0;
  float _lsbPerUt = 1.0f;
};
