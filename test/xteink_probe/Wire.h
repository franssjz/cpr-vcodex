#pragma once

#include <cassert>
#include <cstdint>

// Two bits per address per pass: absent, valid, bad register value, bus error.
struct ProbeBus {
  unsigned profile[2]{};
  unsigned pass = 0, checks = 0, failedReads = 0, reads = 0;
  unsigned firstError = 0;
  uint8_t address = 0, reg = 0, byteIndex = 0;

  void begin(int sda, int scl, uint32_t hz) { assert(pass < 2 && sda == 20 && scl == 0 && hz == 400000); }
  void setTimeOut(int ms) { assert(ms == 6); }
  void end() { ++pass; }
  void beginTransmission(uint8_t addr) { address = addr; }
  void write(uint8_t value) { reg = value; }
  unsigned state() const {
    assert(address == 0x55 || address == 0x68 || address == 0x6B || address == 0x6A);
    unsigned index = address == 0x55 ? 0 : address == 0x68 ? 1 : address == 0x6B ? 2 : 3;
    return (profile[pass] >> (2 * index)) & 3;
  }
  int endTransmission(bool stop) {
    if (!stop) return 0;
    ++checks;
    if (checks == 1 && firstError) return firstError;
    return state() == 0 ? 2 : state() == 3 ? 5 : 0;
  }
  int requestFrom(uint8_t addr, uint8_t length, uint8_t stop) {
    assert(address == addr && stop);
    ++reads;
    if (state() == 0 || state() == 3) {
      ++failedReads;
      return 0;
    }
    byteIndex = 0;
    return length;
  }
  int available() { return 0; }
  uint8_t read() {
    unsigned value = state() == 2 ? 0xffff : address == 0x55 ? (reg == 0x2c ? 63 : 3800) : address == 0x68 ? 0x38 : 5;
    return static_cast<uint8_t>(value >> (8 * byteIndex++));
  }
};
inline ProbeBus Wire;
