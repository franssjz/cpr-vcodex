#pragma once

#include <cstdint>

// Use local civil time so the same settings follow timezone and DST changes.
// A manual toggle survives until the next boundary or a schedule edit.
class ReaderSchedule {
  int previous = -1;

 public:
  bool update(bool enabled, int start, int end, int hour, uint8_t& dark) {
    if (!enabled || start == end || start < 0 || end < 0 || start > 23 || end > 23) {
      previous = -1;
      return false;
    }
    if (hour < 0 || hour > 23) return false;
    const bool night = start < end ? hour >= start && hour < end : hour >= start || hour < end;
    const int key = ((start * 24 + end) * 2) + night;
    if (previous == key) return false;
    previous = key;
    if (dark == night) return false;
    dark = night;
    return true;
  }
};
