"""Compile the production HAL read path against real SDK profiles and instrumented IO."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
hardware = root / 'freeink-sdk/libs/hardware'
source = (root / 'lib/hal/HalPowerManager.cpp').read_text(encoding='utf-8')
header = (root / 'lib/hal/HalPowerManager.h').read_text(encoding='utf-8')
interval = re.search(r'BATTERY_POLL_MS\s*=\s*(\d+);', header).group(1)
start = source.index('uint16_t HalPowerManager::getBatteryPercentage() const')
method = source[start:source.index('\n}', start) + 2]

with tempfile.TemporaryDirectory() as tmp:
    work = Path(tmp)
    unit = work / 'routing.cpp'
    unit.write_text(r"""
#include <Arduino.h>
#include <BoardConfig.h>
#include <cassert>
#include <cstdio>
#include <X4BatteryFilter.h>

static unsigned long now = 100;
unsigned long millis() { return now; }
static int samples, gauges, locks, usbReads;
struct BatteryMonitor {
  uint16_t readMillivolts() const { ++samples; return 3770; }
  static uint16_t percentageFromMillivolts(uint16_t, uint16_t) { return 30; }
  bool readPercentageChecked(uint16_t& out) const {
    ++gauges;
    out = gauges == 1 ? 64 : 63;
    return gauges != 2;
  }
  uint16_t readPercentage() const { assert(false); return 0; }
};
struct Gpio { bool isUsbConnected() const { ++usbReads; return false; } } gpio;
constexpr int portMAX_DELAY = -1;
void xSemaphoreTake(int, int) { assert(locks++ == 0); }
void xSemaphoreGive(int) { assert(--locks == 0); }
struct HalPowerManager {
  int modeMutex = 0;
  mutable unsigned long _batteryLastPollMs = 0;
  mutable int _batteryCachedPercent = 0;
  static constexpr unsigned long BATTERY_POLL_MS = """ + interval + r""";
  uint16_t getBatteryPercentage() const;
};
""" + method + r"""
int main() {
  using namespace BoardConfig;
#if FREEINK_DEVICE_X4PRO
  for (const auto* profile : {&XTEINK_X4_PRO}) {
#else
  for (const auto* profile : {&XTEINK_X3, &XTEINK_X3_UC8279, &XTEINK_X4}) {
#endif
    ACTIVE = *profile;
    HalPowerManager power;
    samples = gauges = usbReads = 0;
    now = 100;
    if (ACTIVE.board == Board::XteinkX4) {
      for (int i=0; i<100; ++i) assert(power.getBatteryPercentage() == 30);
      assert(samples == 5 && !gauges && locks == 0);
      puts("PASS X4 analog battery, 100 redraws and one poll");
    } else {
      assert(ACTIVE.batteryGauge.gaugeAddr != 0);
      assert(power.getBatteryPercentage() == 64);
      now = 1599;
      assert(power.getBatteryPercentage() == 64 && gauges == 1);
      now = 1600;
      assert(power.getBatteryPercentage() == 64 && gauges == 2);
      now = 3100;
      assert(power.getBatteryPercentage() == 63 && gauges == 3);
      assert(samples == 0 && usbReads == 0);
      printf("PASS %s gauge, original 1500ms interval and failed read fallback\n", ACTIVE.name);
    }
  }
}
""")
    for flags in (['-DFREEINK_DEVICE_X4=1', '-DFREEINK_DEVICE_X3=1', '-DCONFIG_IDF_TARGET_ESP32C3=1'],
                  ['-DFREEINK_DEVICE_X4PRO=1']):
        subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', *flags,
                        '-I', hardware / 'XteinkDetect/test/host/stubs', '-I', hardware / 'BoardConfig/include',
                        '-I', root / 'lib/hal', unit, '-o', work / 'test'], check=True)
        subprocess.run([work / 'test'], check=True)
