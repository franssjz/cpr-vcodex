#pragma once

#include <sdkconfig.h>

#if CONFIG_IDF_TARGET_ESP32C3
#include <esp_attr.h>
#include <esp_private/esp_cpu_internal.h>

#include <cstdint>
#include <string>

namespace C3CrashDiagnostics {
void begin();
void clear();
// Only actual frequency changes are recorded, under HalPowerManager's mutex.
void clockChangeStarted(uint32_t fromMhz, uint32_t toMhz);
void clockChangeFinished(bool success);
// Called from the panic handler. Do not allocate, lock or read flash here.
void capture(const esp_cpu_frame_t& frame);
// Runs after reboot, while flash and the SD card are usable.
void append(std::string& report, uint32_t mepc, uint32_t mcause, uint32_t mtval);
}  // namespace C3CrashDiagnostics
#endif
