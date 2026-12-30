#include "C3CrashDiagnostics.h"

#if CONFIG_IDF_TARGET_ESP32C3
#include <esp_app_desc.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_timer.h>
#include <soc/rtc_cntl_reg.h>
#include <soc/soc.h>
#include <soc/system_reg.h>
#include <spi_flash_mmap.h>

#include <cstdio>
#include <cstring>

namespace C3CrashDiagnostics {
namespace {
constexpr uint32_t snapshotMagic = 0x43334431;  // C3D1
constexpr size_t registerCount = 29;
// A panic may interrupt either write, so partial records are explicitly marked.
enum class Phase : uint32_t { None, RecordingStart, Started, RecordingEnd, Succeeded, Failed };
struct Transition {
  Phase phase;
  uint32_t fromMhz;
  uint32_t toMhz;
  uint64_t startUs;
  uint64_t endUs;
};
struct Retained {
  volatile uint32_t magic;
  uint32_t sysclk;
  uint32_t cpuPeriod;
  uint32_t apbStored;
  uint32_t bootIdentityKnown;
  uint64_t panicUs;
  uint8_t elfSha[32];
  Transition last;
  uint32_t registers[registerCount];
};
static_assert(sizeof(Retained) <= 256, "Bound retained crash diagnostics for C3 RTC memory");
RTC_NOINIT_ATTR Retained snapshot;
// These live values are not retained or updated while the crash report is being saved.
// The C3 has one core; the power mutex serializes its normal-context writers.
volatile Transition live{};
uint8_t liveElfSha[32]{};
volatile bool ready = false;

void addHex(std::string& report, const char* name, uint32_t value) {
  char buffer[16];
  snprintf(buffer, sizeof(buffer), "0x%08lX", static_cast<unsigned long>(value));
  report += name;
  report += buffer;
  report += '\n';
}
void addNumber(std::string& report, const char* name, uint64_t value) {
  report += name;
  report += std::to_string(value);
  report += '\n';
}

// Never dereference MEPC: it may be invalid, unmapped or corrupt. Translate
// both endpoints, require a contiguous range in the same running app, and
// read using the normal flash driver after reboot (also handles encryption).
bool readInstruction(uint32_t pc, uint32_t* word, size_t bytes) {
  if ((pc & 1u) != 0 || pc < SOC_IROM_LOW || pc > SOC_IROM_HIGH - bytes) return false;
  const auto* partition = esp_ota_get_running_partition();
  if (!partition || partition->size < bytes) return false;
  const auto first = spi_flash_cache2phys(reinterpret_cast<const void*>(pc));
  const auto last = spi_flash_cache2phys(reinterpret_cast<const void*>(pc + bytes - 1));
  if (first == SPI_FLASH_CACHE2PHYS_FAIL || last == SPI_FLASH_CACHE2PHYS_FAIL || first < partition->address ||
      first - partition->address > partition->size - bytes || last != first + bytes - 1) {
    return false;
  }
  uint8_t raw[4]{};
  if (esp_partition_read(partition, first - partition->address, raw, bytes) != ESP_OK) return false;
  *word = uint32_t(raw[0]) | (uint32_t(raw[1]) << 8) | (uint32_t(raw[2]) << 16) | (uint32_t(raw[3]) << 24);
  return true;
}
}  // namespace

void begin() {
  const auto* app = esp_app_get_description();
  if (!app) return;
  memcpy(liveElfSha, app->app_elf_sha256, sizeof(liveElfSha));
  asm volatile("" ::: "memory");
  ready = true;
}

void IRAM_ATTR clear() { snapshot.magic = 0; }

void clockChangeStarted(uint32_t fromMhz, uint32_t toMhz) {
  live.phase = Phase::RecordingStart;
  live.fromMhz = fromMhz;
  live.toMhz = toMhz;
  live.startUs = esp_timer_get_time();
  live.endUs = 0;
  live.phase = Phase::Started;
}

void clockChangeFinished(bool success) {
  live.phase = Phase::RecordingEnd;
  live.endUs = esp_timer_get_time();
  live.phase = success ? Phase::Succeeded : Phase::Failed;
}

void IRAM_ATTR capture(const esp_cpu_frame_t& frame) {
  snapshot.magic = 0;
  snapshot.sysclk = REG_READ(SYSTEM_SYSCLK_CONF_REG);
  snapshot.cpuPeriod = REG_READ(SYSTEM_CPU_PER_CONF_REG);
  // The IDF stores the APB frequency twice in RTC STORE5, not a live bus measurement.
  snapshot.apbStored = REG_READ(RTC_CNTL_STORE5_REG);
  snapshot.bootIdentityKnown = ready;
  snapshot.panicUs = 0;
  if (ready) {
    // The C3 systimer get_time implementation is lock-free and resides in IRAM.
    snapshot.panicUs = esp_timer_get_time();
    for (size_t i = 0; i < sizeof(liveElfSha); ++i) snapshot.elfSha[i] = liveElfSha[i];
  }
  snapshot.last.phase = live.phase;
  if (live.phase != Phase::None && live.phase != Phase::RecordingStart) {
    snapshot.last.fromMhz = live.fromMhz;
    snapshot.last.toMhz = live.toMhz;
    snapshot.last.startUs = live.startUs;
    if (live.phase == Phase::Succeeded || live.phase == Phase::Failed) snapshot.last.endUs = live.endUs;
  }
  // MEPC/RA/SP/S0/S2/MCAUSE/MTVAL/MSTATUS are in the existing panic record.
  snapshot.registers[0] = frame.gp;
  snapshot.registers[1] = frame.tp;
  snapshot.registers[2] = frame.t0;
  snapshot.registers[3] = frame.t1;
  snapshot.registers[4] = frame.t2;
  snapshot.registers[5] = frame.s1;
  snapshot.registers[6] = frame.a0;
  snapshot.registers[7] = frame.a1;
  snapshot.registers[8] = frame.a2;
  snapshot.registers[9] = frame.a3;
  snapshot.registers[10] = frame.a4;
  snapshot.registers[11] = frame.a5;
  snapshot.registers[12] = frame.a6;
  snapshot.registers[13] = frame.a7;
  snapshot.registers[14] = frame.s3;
  snapshot.registers[15] = frame.s4;
  snapshot.registers[16] = frame.s5;
  snapshot.registers[17] = frame.s6;
  snapshot.registers[18] = frame.s7;
  snapshot.registers[19] = frame.s8;
  snapshot.registers[20] = frame.s9;
  snapshot.registers[21] = frame.s10;
  snapshot.registers[22] = frame.s11;
  snapshot.registers[23] = frame.t3;
  snapshot.registers[24] = frame.t4;
  snapshot.registers[25] = frame.t5;
  snapshot.registers[26] = frame.t6;
  snapshot.registers[27] = frame.mtvec;
  snapshot.registers[28] = frame.mhartid;
  asm volatile("" ::: "memory");
  snapshot.magic = snapshotMagic;
}

void append(std::string& report, uint32_t mepc, uint32_t mcause, uint32_t mtval) {
  if (snapshot.magic != snapshotMagic) return;
  report += "\n\nC3 crash diagnostics (clock registers captured at panic):\n";
  addHex(report, "SYSCLK_CONF: ", snapshot.sysclk);
  addHex(report, "CPU_PER_CONF: ", snapshot.cpuPeriod);
  addHex(report, "RTC APB frequency register (IDF cached): ", snapshot.apbStored);
  const uint32_t source = (snapshot.sysclk & SYSTEM_SOC_CLK_SEL_M) >> SYSTEM_SOC_CLK_SEL_S;
  const uint32_t divider = ((snapshot.sysclk & SYSTEM_PRE_DIV_CNT_M) >> SYSTEM_PRE_DIV_CNT_S) + 1;
  const uint32_t period = (snapshot.cpuPeriod & SYSTEM_CPUPERIOD_SEL_M) >> SYSTEM_CPUPERIOD_SEL_S;
  report += "CPU clock source: ";
  if (source == 0) {
    report += "XTAL\n";
    addNumber(report, "XTAL divider: ", divider);
  } else if (source == 1) {
    report += "PLL\n";
    if (period <= 1) addNumber(report, "PLL CPU MHz: ", period == 0 ? 80 : 160);
  } else {
    report += "Other/unknown\n";
  }
  if (snapshot.bootIdentityKnown == 1) {
    addNumber(report, "Panic uptime (ms): ", snapshot.panicUs / 1000);
    report += "Fault firmware ELF SHA256: ";
    for (const uint8_t byte : snapshot.elfSha) {
      char hex[3];
      snprintf(hex, sizeof(hex), "%02x", static_cast<unsigned>(byte));
      report += hex;
    }
    report += '\n';
  }
  if (snapshot.last.phase == Phase::None) {
    report += "Last clock change: none recorded\n";
  } else if (snapshot.last.phase == Phase::RecordingStart) {
    report += "Last clock change: interrupted while recording start\n";
  } else if (snapshot.last.phase == Phase::Started || snapshot.last.phase == Phase::RecordingEnd ||
             snapshot.last.phase == Phase::Succeeded || snapshot.last.phase == Phase::Failed) {
    report += "Last clock change: " + std::to_string(snapshot.last.fromMhz) + " -> " +
              std::to_string(snapshot.last.toMhz) + " MHz\n";
    addNumber(report, "Clock change started (ms): ", snapshot.last.startUs / 1000);
    if (snapshot.last.phase == Phase::Succeeded || snapshot.last.phase == Phase::Failed) {
      report += snapshot.last.phase == Phase::Succeeded ? "Clock change result: succeeded\n"
                                                        : "Clock change result: failed\n";
      addNumber(report, "Clock change finished (ms): ", snapshot.last.endUs / 1000);
      if (snapshot.bootIdentityKnown == 1 && snapshot.last.endUs <= snapshot.panicUs) {
        addNumber(report, "Elapsed since clock change (ms): ", (snapshot.panicUs - snapshot.last.endUs) / 1000);
      }
    } else {
      report += "Clock change result: incomplete\n";
    }
  } else {
    report += "Last clock change: invalid retained phase\n";
  }
#if CONFIG_HEAP_POISONING_LIGHT
  report += "Heap poisoning: light\n";
#elif CONFIG_HEAP_POISONING_COMPREHENSIVE
  report += "Heap poisoning: comprehensive\n";
#else
  report += "Heap poisoning: disabled\n";
#endif
#if CONFIG_ESP_TASK_WDT_EN && CONFIG_ESP_TASK_WDT_INIT
  report += "Task watchdog: configured and initialized\n";
#else
  report += "Task watchdog: not automatically initialized\n";
#endif
  report += "Additional RISC-V registers:\n";
  constexpr const char* names[registerCount] = {
      "GP: ", "TP: ",  "T0: ",  "T1: ", "T2: ", "S1: ", "A0: ", "A1: ",    "A2: ",     "A3: ",
      "A4: ", "A5: ",  "A6: ",  "A7: ", "S3: ", "S4: ", "S5: ", "S6: ",    "S7: ",     "S8: ",
      "S9: ", "S10: ", "S11: ", "T3: ", "T4: ", "T5: ", "T6: ", "MTVEC: ", "MHARTID: "};
  for (size_t i = 0; i < registerCount; ++i) addHex(report, names[i], snapshot.registers[i]);
  if (mcause != 2) return;
  const auto* app = esp_app_get_description();
  // The report may be retried after a software restart or firmware update.
  // Do not compare a fault address against another firmware's mappings.
  if (snapshot.bootIdentityKnown != 1 || !app ||
      memcmp(snapshot.elfSha, app->app_elf_sha256, sizeof(snapshot.elfSha)) != 0) {
    report += "MEPC flash readback: unavailable (fault image identity unknown or changed)\n";
    return;
  }
  uint32_t word = 0;
  const bool fourBytes = readInstruction(mepc, &word, 4);
  if (fourBytes) {
    addHex(report, "MEPC flash readback after reboot (4 bytes, little-endian): ", word);
  } else if (readInstruction(mepc, &word, 2)) {
    addHex(report, "MEPC flash readback after reboot (2 bytes, little-endian): ", word);
  } else {
    report += "MEPC flash readback: unavailable (not a readable running-app flash range)\n";
    return;
  }
  if (mtval != 0) {
    addHex(report, "MTVAL XOR flash readback (low 16 bits): ", (mtval ^ word) & 0xffffu);
    if (fourBytes && (mtval & 3u) == 3u) addHex(report, "MTVAL XOR flash readback (32 bits): ", mtval ^ word);
  } else {
    report += "MTVAL is zero; CPU instruction bits may be unavailable\n";
  }
}
}  // namespace C3CrashDiagnostics
#endif
