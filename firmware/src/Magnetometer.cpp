#include "Magnetometer.h"

// All three chips are configured for their ~8 gauss range: a magnet on the latch
// a few cm away easily saturates the more sensitive 2 gauss ranges.

namespace {
constexpr uint8_t QMC5883L_ADDR = 0x0D;
constexpr uint8_t QMC5883P_ADDR = 0x2C;
constexpr uint8_t HMC5883L_ADDR = 0x1E;

inline int16_t le16(const uint8_t *p) { return (int16_t)((uint16_t)p[1] << 8 | p[0]); }
inline int16_t be16(const uint8_t *p) { return (int16_t)((uint16_t)p[0] << 8 | p[1]); }
}  // namespace

bool Magnetometer::begin(TwoWire &wire) {
  _wire = &wire;
  _chip = MagChip::None;

  if (ack(QMC5883P_ADDR)) {
    _addr = QMC5883P_ADDR;
    if (initQmc5883p()) { _chip = MagChip::QMC5883P; return true; }
  }
  if (ack(QMC5883L_ADDR)) {
    _addr = QMC5883L_ADDR;
    if (initQmc5883l()) { _chip = MagChip::QMC5883L; return true; }
  }
  if (ack(HMC5883L_ADDR)) {
    _addr = HMC5883L_ADDR;
    if (initHmc5883l()) { _chip = MagChip::HMC5883L; return true; }
  }

  _addr = 0;
  return false;
}

const char *Magnetometer::chipName() const {
  switch (_chip) {
    case MagChip::QMC5883L: return "QMC5883L";
    case MagChip::QMC5883P: return "QMC5883P";
    case MagChip::HMC5883L: return "HMC5883L";
    default: return "none";
  }
}

// ---------------------------------------------------------------- QMC5883L
bool Magnetometer::initQmc5883l() {
  uint8_t id = 0;
  if (readRegs(0x0D, &id, 1) && id != 0xFF) {
    Serial.printf("[mag] warning: device at 0x0D has chip id 0x%02X (expected 0xFF), trying anyway\n", id);
  }
  if (!writeReg(0x0A, 0x80)) return false;  // soft reset
  delay(10);
  if (!writeReg(0x0B, 0x01)) return false;  // SET/RESET period (datasheet recommended)
  // Control 1: OSR=512 (00) | RNG=8G (01) | ODR=50Hz (01) | MODE=continuous (01)
  if (!writeReg(0x09, 0b00010101)) return false;
  _lsbPerUt = 30.0f;  // 3000 LSB/gauss at 8G
  delay(20);
  return true;
}

// ---------------------------------------------------------------- QMC5883P
bool Magnetometer::initQmc5883p() {
  uint8_t id = 0;
  if (readRegs(0x00, &id, 1) && id != 0x80) {
    Serial.printf("[mag] warning: device at 0x2C has chip id 0x%02X (expected 0x80), trying anyway\n", id);
  }
  if (!writeReg(0x0B, 0x80)) return false;  // soft reset (bit 7 self-clears)
  delay(50);
  if (!writeReg(0x29, 0x06)) return false;  // axis sign definition (datasheet init sequence)
  // Control 2: RNG=8G (10) | SET/RESET on (00)
  if (!writeReg(0x0B, 0b00001000)) return false;
  // Control 1: OSR2=8 (11) | OSR1=8 (00) | ODR=50Hz (01) | MODE=normal (01)
  if (!writeReg(0x0A, 0b11000101)) return false;
  _lsbPerUt = 37.5f;  // 3750 LSB/gauss at 8G
  delay(20);
  return true;
}

// ---------------------------------------------------------------- HMC5883L
bool Magnetometer::initHmc5883l() {
  uint8_t id[3] = {0};
  if (readRegs(0x0A, id, 3) && !(id[0] == 'H' && id[1] == '4' && id[2] == '3')) {
    Serial.printf("[mag] warning: device at 0x1E has id %02X %02X %02X (expected 'H43'), trying anyway\n",
                  id[0], id[1], id[2]);
  }
  // Config A: 8-sample average (11) | 30Hz output (101) | normal bias (00)
  if (!writeReg(0x00, 0b01110100)) return false;
  // Config B: gain +-8.1 gauss (111)
  if (!writeReg(0x01, 0b11100000)) return false;
  // Mode: continuous measurement
  if (!writeReg(0x02, 0x00)) return false;
  _lsbPerUt = 2.3f;  // 230 LSB/gauss at 8.1G
  delay(70);
  return true;
}

// ---------------------------------------------------------------- reading
bool Magnetometer::read(MagReading &out) {
  uint8_t b[7];

  switch (_chip) {
    case MagChip::QMC5883L:
      // 0x00..0x05 = X,Y,Z little-endian, 0x06 = status (bit1 = overflow)
      if (!readRegs(0x00, b, 7)) return false;
      out.rawX = le16(&b[0]);
      out.rawY = le16(&b[2]);
      out.rawZ = le16(&b[4]);
      out.overflow = b[6] & 0x02;
      break;

    case MagChip::QMC5883P: {
      // 0x01..0x06 = X,Y,Z little-endian, 0x09 = status (bit1 = overflow)
      if (!readRegs(0x01, b, 6)) return false;
      uint8_t status = 0;
      if (!readRegs(0x09, &status, 1)) return false;
      out.rawX = le16(&b[0]);
      out.rawY = le16(&b[2]);
      out.rawZ = le16(&b[4]);
      out.overflow = status & 0x02;
      break;
    }

    case MagChip::HMC5883L:
      // 0x03..0x08 = X,Z,Y big-endian (note the Z/Y order); -4096 means overflow
      if (!readRegs(0x03, b, 6)) return false;
      out.rawX = be16(&b[0]);
      out.rawZ = be16(&b[2]);
      out.rawY = be16(&b[4]);
      out.overflow = out.rawX == -4096 || out.rawY == -4096 || out.rawZ == -4096;
      break;

    default:
      return false;
  }

  out.x = out.rawX / _lsbPerUt;
  out.y = out.rawY / _lsbPerUt;
  out.z = out.rawZ / _lsbPerUt;
  return true;
}

// ---------------------------------------------------------------- I2C helpers
bool Magnetometer::ack(uint8_t addr) {
  _wire->beginTransmission(addr);
  return _wire->endTransmission() == 0;
}

bool Magnetometer::writeReg(uint8_t reg, uint8_t val) {
  _wire->beginTransmission(_addr);
  _wire->write(reg);
  _wire->write(val);
  return _wire->endTransmission() == 0;
}

bool Magnetometer::readRegs(uint8_t reg, uint8_t *buf, uint8_t len) {
  _wire->beginTransmission(_addr);
  _wire->write(reg);
  if (_wire->endTransmission(false) != 0) return false;
  if (_wire->requestFrom(_addr, len) != len) return false;
  for (uint8_t i = 0; i < len; i++) buf[i] = _wire->read();
  return true;
}
