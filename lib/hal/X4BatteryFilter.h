#pragma once

#include <algorithm>
#include <cstdint>

// Only the original X4 estimates charge from the battery divider on GPIO0.
// Poll lazily so redrawing the screen never advances the filter by itself.
class X4BatteryFilter {
  static constexpr uint32_t POLL_MS = 30000;
  static constexpr uint32_t RETRY_MS = 1500;
  static constexpr uint16_t UNKNOWN = 101;
  uint32_t lastPoll = 0;
  uint16_t tenths = 0;
  uint16_t notch = UNKNOWN;
  bool plugged = false;
  bool started = false;
  bool retry = false;

 public:
  template <typename Monitor>
  uint16_t read(const Monitor& battery, uint32_t now, bool usb) {
    const bool changed = started && plugged != usb;
    if (started && !changed && now - lastPoll < (retry ? RETRY_MS : POLL_MS)) return tenths / 10;
    started = true;
    lastPoll = now;
    plugged = usb;
    // Do not blend the voltage under charge with the resting voltage.
    if (changed) notch = UNKNOWN;

    uint16_t samples[5];
    unsigned count = 0;
    for (unsigned i = 0; i < 5; ++i) {
      const auto mv = battery.readMillivolts();
      // Keep genuine empty-cell readings, reject ADC errors and impossible spikes.
      if (mv >= 2500 && mv <= 4500) samples[count++] = mv;
    }
    retry = count < 3;
    if (retry) return tenths / 10;

    std::sort(samples, samples + count);
    const uint16_t mv = count == 4 ? (samples[1] + samples[2]) / 2 : samples[count / 2];
    const bool first = notch == UNKNOWN;
    // The SDK expects the previous raw 10% notch, not the smoothed display value.
    notch = Monitor::percentageFromMillivolts(mv, notch);
    const int target = 10 * notch;
    if (first || notch < 20) {
      // Never hide a low battery from the sleep-time Wi-Fi guard.
      tenths = target;
    } else {
      // Move 10% towards the reading per poll, symmetrically in either direction.
      const int delta = target - tenths;
      tenths += (delta + (delta < 0 ? -9 : 9)) / 10;
    }
    return tenths / 10;
  }
};
