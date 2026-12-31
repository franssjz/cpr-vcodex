#include <gtest/gtest.h>

#include <array>
#include <cstdint>

#include "X4BatteryFilter.h"

namespace {
struct FakeBattery {
  std::array<uint16_t, 5> samples{};
  mutable unsigned reads = 0;
  uint16_t readMillivolts() const { return samples[reads++ % samples.size()]; }

  // Model the 20/30 boundary of the SDK. The simulator replay uses the full SDK curve.
  static uint16_t percentageFromMillivolts(uint16_t mv, uint16_t previous) {
    if (mv < 3500) return 0;
    if (mv < 3710) return 10;
    if (mv >= 4150) return 100;
    if ((previous == 20 || previous == 30) && mv >= 3747 && mv < 3763) return previous;
    return mv >= 3755 ? 30 : 20;
  }
};

TEST(X4Battery, RedrawsAtBootAndBeforeDeadlineDoNotSample) {
  FakeBattery battery;
  X4BatteryFilter filter;
  battery.samples.fill(3756);
  EXPECT_EQ(filter.read(battery, 0, false), 30);
  battery.samples.fill(3740);
  for (uint32_t t = 0; t < 30000; t += 37) EXPECT_EQ(filter.read(battery, t, false), 30);
  EXPECT_EQ(battery.reads, 5u);
  EXPECT_EQ(filter.read(battery, 30000, false), 29);
  EXPECT_EQ(battery.reads, 10u);
}

TEST(X4Battery, MedianAndDeadbandIgnoreNoisyPageTurns) {
  X4BatteryFilter filter;
  FakeBattery battery{{3756, 2500, 3756, 4200, 3756}};
  EXPECT_EQ(filter.read(battery, 100, false), 30);
  battery.samples = {3754, 3754, 0, 3756, 3754};
  for (uint32_t t = 30100; t < 900000; t += 30000) EXPECT_EQ(filter.read(battery, t, false), 30);
  battery.samples = {0, 0, 3740, 3740, 4500};
  EXPECT_EQ(filter.read(battery, 900100, false), 29);
}

TEST(X4Battery, InvalidBurstKeepsLastValueAndRetries) {
  FakeBattery battery;
  X4BatteryFilter filter;
  EXPECT_EQ(filter.read(battery, 0, false), 0);
  battery.samples.fill(3756);
  EXPECT_EQ(filter.read(battery, 1499, false), 0);
  EXPECT_EQ(filter.read(battery, 1500, false), 30);
  battery.samples = {0, 1000, 65535, 3600, 4200};
  EXPECT_EQ(filter.read(battery, 31500, false), 30);
  battery.samples.fill(3680);
  EXPECT_EQ(filter.read(battery, 32999, false), 30);
  EXPECT_EQ(filter.read(battery, 33000, false), 10);
  EXPECT_EQ(battery.reads, 20u);
}

TEST(X4Battery, UsbTransitionsResampleAndResetHistory) {
  FakeBattery battery;
  X4BatteryFilter filter;
  battery.samples.fill(3756);
  EXPECT_EQ(filter.read(battery, 1, false), 30);
  battery.samples.fill(4200);
  EXPECT_EQ(filter.read(battery, 2, true), 100);
  battery.samples.fill(0);
  EXPECT_EQ(filter.read(battery, 3, false), 100);
  battery.samples.fill(3740);
  EXPECT_EQ(filter.read(battery, 1503, false), 20);
}

TEST(X4Battery, MillisWrapAndLowBattery) {
  FakeBattery battery;
  X4BatteryFilter filter;
  battery.samples.fill(4200);
  EXPECT_EQ(filter.read(battery, UINT32_MAX - 1000, false), 100);
  battery.samples.fill(3450);
  EXPECT_EQ(filter.read(battery, 28998, false), 100);
  EXPECT_EQ(filter.read(battery, 28999, false), 0);
  EXPECT_EQ(battery.reads, 10u);
}

TEST(X4Battery, RealChangeConvergesAndUsesRawNotchForHysteresis) {
  FakeBattery battery;
  X4BatteryFilter filter;
  battery.samples.fill(3740);
  EXPECT_EQ(filter.read(battery, 0, false), 20);
  battery.samples.fill(3770);
  EXPECT_EQ(filter.read(battery, 30000, false), 21);
  battery.samples.fill(3754);
  EXPECT_EQ(filter.read(battery, 60000, false), 21);
  for (uint32_t t = 90000; t < 1800000; t += 30000) filter.read(battery, t, false);
  EXPECT_EQ(filter.read(battery, 1800000, false), 30);
}
}  // namespace
