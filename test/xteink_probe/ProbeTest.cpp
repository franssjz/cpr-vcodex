#include <Arduino.h>
#include <BoardConfig.h>
#include <Wire.h>
#include <XteinkDetect.h>

#include <cassert>
#include <cstdio>

void pinMode(int pin, int mode) { assert((pin == 20 || pin == 0) && mode == INPUT); }
void delay(unsigned long ms) { assert(ms == 2); }

#if FREEINK_DEVICE_X4PRO
int main() {
  uint8_t a = 1, b = 1;
  assert(freeink::detectXteinkVerdict(&a, &b) == freeink::XteinkVerdict::Inconclusive);
  assert(!a && !b && !Wire.pass && !Wire.checks && !Wire.reads);
  assert(BoardConfig::ACTIVE.sensors.rtcAddr == 0x51);
  assert(BoardConfig::ACTIVE.sensors.imuAddr == 0);
  puts("X4 Pro: no C3 probing, RTC configured");
}
#else
namespace original {
freeink::XteinkVerdict detectXteinkVerdict(uint8_t*, uint8_t*);
}

int main() {
  using Verdict = freeink::XteinkVerdict;
  const auto& x4 = BoardConfig::XTEINK_X4;
  assert(!x4.sensors.rtcAddr && !x4.sensors.imuAddr);
  for (const auto* x3 : {&BoardConfig::XTEINK_X3, &BoardConfig::XTEINK_X3_UC8279}) {
    assert(x3->sensors.rtcAddr == 0x68 && x3->sensors.imuAddr == 0x6B);
    assert(x3->batteryGauge.gaugeAddr == 0x55);
  }
  for (unsigned first = 0; first < 256; ++first) {
    for (unsigned second = 0; second < 256; ++second) {
      uint8_t a, b, c, d;
      Wire = ProbeBus{{first, second}};
      auto expected = original::detectXteinkVerdict(&a, &b);
      if (!first && !second) assert(Wire.failedReads == 8);
      Wire = ProbeBus{{first, second}};
      auto actual = freeink::detectXteinkVerdict(&c, &d);
      assert(expected == actual && a == c && b == d && Wire.pass == 2);
      if (!first && !second) assert(!Wire.reads && Wire.checks == 16 && actual == Verdict::X4Confirmed);
      if (first == 255 && second == 255) assert(Wire.failedReads == 8);
    }
  }
  // Only the gauge and the alternate IMU address respond.
  Wire = ProbeBus{{65, 65}};
  assert(freeink::detectXteinkVerdict() == Verdict::X3Confirmed);
  assert(Wire.reads == 6 && Wire.failedReads == 0);
  for (unsigned error : {2, 5}) {
    // All four addresses respond, even if the first presence check fails.
    Wire = ProbeBus{{85, 85}};
    Wire.firstError = error;
    assert(freeink::detectXteinkVerdict() == Verdict::X3Confirmed);
    assert(Wire.reads == 8 && Wire.failedReads == 0);
  }
  puts("X3/X4: 65536 equivalent verdicts and scores, transient errors recovered, absent X4 sensors skipped");
}
#endif
