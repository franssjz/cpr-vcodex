"""X4 voltage replay. Run --instrument on a disposable simulator HAL before compiling, then pass the program."""
import argparse
import os
from pathlib import Path
import re
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def instrument(hal):
    # The simulator normally returns a fixed 100%. Use the firmware's filter
    # and the actual voltage conversion functions from the pinned SDK.
    sdk = (ROOT / 'freeink-sdk/libs/hardware/BatteryMonitor/src/BatteryMonitor.cpp').read_text(encoding='utf-8')
    start = sdk.index('constexpr uint16_t LIION_NOTCH_MV')
    end = sdk.index('\n}', sdk.index('uint16_t BatteryMonitor::percentageFromMillivolts(uint16_t millivolts,'))
    curve = sdk[start:end + 2].replace('BatteryMonitor::', 'ReplayMonitor::')
    original = 'uint16_t HalPowerManager::getBatteryPercentage() const { return 100; }'
    code = (ROOT / 'lib/hal/X4BatteryFilter.h').read_text(encoding='utf-8').replace('#pragma once', '') + r"""
#include <Arduino.h>
#include <cstdio>
#include <cstdlib>
namespace {
struct ReplayMonitor {
  mutable unsigned count = 0;
  uint16_t readMillivolts() const {
    // One bad conversion per group plus noise on both sides of 3755 mV.
    constexpr uint16_t samples[] = {3756, 3754, 4200, 3756, 3754, 3754, 3754, 0, 3756, 3754};
    return samples[count++ % 10];
  }
  static uint16_t percentageFromMillivolts(uint16_t);
  static uint16_t percentageFromMillivolts(uint16_t, uint16_t);
};
""" + curve + r"""
}
uint16_t HalPowerManager::getBatteryPercentage() const {
  if (!std::getenv("CPR_SIM_BATTERY")) return 100;
  static ReplayMonitor adc;
  static X4BatteryFilter filter;
  const uint32_t now = millis();
  const auto percent = filter.read(adc, now, false);
  std::fprintf(stderr, "X4BAT %u %u %u\n", unsigned(now), adc.count, unsigned(percent));
  return percent;
}
"""
    file = hal / 'src/HalPowerManager.cpp'
    text = file.read_text(encoding='utf-8')
    if text.count(original) != 1:
        raise ValueError('Expected an unmodified disposable simulator HAL')
    file.write_text(text.replace(original, code), encoding='utf-8')


def run(program):
    from epub_image_grayscale import crop
    from stable_pages_power_stats import run_case
    root = Path(tempfile.mkdtemp(prefix='battery-x4-'))
    print(root, flush=True)
    os.environ['CPR_SIM_BATTERY'] = '1'
    _, log, images = run_case(program.resolve(), root, 'battery',
                              settings={'statusBarBattery': 1, 'hideBatteryPercentage': 0},
                              events=';'.join(f'{ms}:POWER:80' for ms in range(6000, 39500, 2000)) + ';42500:QUIT',
                              captures={'early': 5200, 'later': 40500})
    rows = [tuple(map(int, row)) for row in re.findall(r'X4BAT (\d+) (\d+) (\d+)', log)]
    print(rows)
    assert len(rows) >= 10 and images['early'] != images['later']
    assert 'Progress saved: Chapter 0, Page 17,' in log
    # Compare the icon and the digits in the 480 x 800 X4 portrait footer.
    before, after = [crop(images[key], 8, 778, 65, 795) for key in ('early', 'later')]
    assert before == after and len(set(before)) > 1
    assert {percent for _, _, percent in rows} == {30}
    assert {samples for _, samples, _ in rows} == {5, 10}
    assert all(samples == (5 if ms - rows[0][0] < 30000 else 10) for ms, samples, _ in rows)
    print('PASS X4: stable 30%, two ADC polls across repeated page turns')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--instrument', type=Path)
    parser.add_argument('program', type=Path, nargs='?')
    args = parser.parse_args()
    if args.instrument:
        instrument(args.instrument)
    elif args.program:
        run(args.program)
    else:
        parser.error('specify --instrument HAL or program')
