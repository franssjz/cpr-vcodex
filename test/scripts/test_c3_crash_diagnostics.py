"""Run the actual C3 retained clock/register/readback implementation on the host."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]

STUBS = {
    "sdkconfig.h": """#pragma once
#define CONFIG_IDF_TARGET_ESP32C3 1
#define CONFIG_HEAP_POISONING_LIGHT 1
#define CONFIG_HEAP_POISONING_COMPREHENSIVE 0
#define CONFIG_ESP_TASK_WDT_EN 1
#define CONFIG_ESP_TASK_WDT_INIT 1
""",
    "esp_attr.h": "#pragma once\n#define IRAM_ATTR\n#define RTC_NOINIT_ATTR\n",
    "esp_private/esp_cpu_internal.h": """#pragma once
#include <cstdint>
struct esp_cpu_frame_t {
    uint32_t gp, tp, t0, t1, t2, s1, a0, a1, a2, a3, a4, a5, a6, a7,
        s3, s4, s5, s6, s7, s8, s9, s10, s11, t3, t4, t5, t6, mtvec, mhartid;
};
""",
    "esp_app_desc.h": """#pragma once
#include <cstdint>
struct esp_app_desc_t { uint8_t app_elf_sha256[32]; };
const esp_app_desc_t* esp_app_get_description();
""",
    "esp_partition.h": """#pragma once
#include <cstddef>
#include <cstdint>
struct esp_partition_t { uint32_t address, size; };
constexpr int ESP_OK = 0;
int esp_partition_read(const esp_partition_t*, size_t offset, void* dst, size_t length);
""",
    "esp_ota_ops.h": "#pragma once\n#include <esp_partition.h>\nconst esp_partition_t* esp_ota_get_running_partition();\n",
    "esp_timer.h": "#pragma once\n#include <cstdint>\nint64_t esp_timer_get_time();\n",
    "soc/rtc_cntl_reg.h": "#pragma once\n#define RTC_CNTL_STORE5_REG 5\n",
    "soc/soc.h": """#pragma once
#define SOC_IROM_LOW 0x42000000u
#define SOC_IROM_HIGH 0x42800000u
#define REG_READ(x) readReg(x)
unsigned readReg(unsigned);
""",
    "soc/system_reg.h": """#pragma once
#define SYSTEM_SYSCLK_CONF_REG 1
#define SYSTEM_CPU_PER_CONF_REG 2
#define SYSTEM_SOC_CLK_SEL_M (3u << 10)
#define SYSTEM_SOC_CLK_SEL_S 10
#define SYSTEM_PRE_DIV_CNT_M 1023u
#define SYSTEM_PRE_DIV_CNT_S 0
#define SYSTEM_CPUPERIOD_SEL_M 3u
#define SYSTEM_CPUPERIOD_SEL_S 0
""",
    "spi_flash_mmap.h": """#pragma once
#include <cstddef>
#include <cstdint>
#define SPI_FLASH_CACHE2PHYS_FAIL UINT32_MAX
size_t spi_flash_cache2phys(const void* cached);
""",
}

HARNESS = r'''
#include <cassert>
#include <cstring>
#include "C3CrashDiagnostics.cpp"

esp_app_desc_t app{};
esp_partition_t partition{0x10000, 0x1000};
bool hasApp = true, hasPartition = true, mappingGood = true, readsGood = true, contiguous = true;
uint32_t virtualBase = SOC_IROM_LOW + 0x100;
uint32_t sysclk = 3, period = 1, apb = 0x12341234;
uint64_t now = 0;
unsigned reads = 0, lookups = 0;
const esp_app_desc_t* esp_app_get_description() { return hasApp ? &app : nullptr; }
const esp_partition_t* esp_ota_get_running_partition() { return hasPartition ? &partition : nullptr; }
int64_t esp_timer_get_time() { return now; }
unsigned readReg(unsigned reg) {
    if (reg == SYSTEM_SYSCLK_CONF_REG) return sysclk;
    if (reg == SYSTEM_CPU_PER_CONF_REG) return period;
    assert(reg == RTC_CNTL_STORE5_REG); return apb;
}
size_t spi_flash_cache2phys(const void* ptr) {
    ++lookups;
    if (!mappingGood) return SPI_FLASH_CACHE2PHYS_FAIL;
    size_t addr = reinterpret_cast<uintptr_t>(ptr);
    return 0x10000 + addr - virtualBase + (!contiguous && (addr & 1) ? 4 : 0);
}
int esp_partition_read(const esp_partition_t* part, size_t offset, void* dst, size_t len) {
    ++reads;
    assert(part == &partition && offset + len <= part->size && (len == 2 || len == 4));
    if (!readsGood) return -1;
    const uint8_t instruction[] = {0x05, 0x44, 0x63, 0xf4};
    memcpy(dst, instruction, len); return ESP_OK;
}
std::string report(uint32_t pc = SOC_IROM_LOW + 0x100, uint32_t cause = 2, uint32_t mtval = 0xf4634407) {
    std::string s; C3CrashDiagnostics::append(s, pc, cause, mtval); return s;
}
void has(const std::string& s, const char* value) { assert(s.find(value) != std::string::npos); }
int main() {
    using namespace C3CrashDiagnostics;
    esp_cpu_frame_t f{};
    f.a5 = 0x11223344;
    clear(); assert(report().empty());
    capture(f); has(report(), "identity unknown or changed"); assert(reads == 0);
    for (size_t i = 0; i < 32; ++i) app.app_elf_sha256[i] = i;
    begin();
    now = 1000000; clockChangeStarted(160, 10);
    now = 1000300; clockChangeFinished(true);
    now = 1009000;
    capture(f);
    assert(reads == 0 && lookups == 0);  // Do not access flash in panic.
    // Normal context changes after the panic must not change the saved snapshot.
    sysclk = 1u << 10; now = 2000000; clockChangeStarted(10, 160); clockChangeFinished(true);
    std::string s = report();
    has(s, "CPU clock source: XTAL"); has(s, "XTAL divider: 4");
    has(s, "Panic uptime (ms): 1009"); has(s, "Last clock change: 160 -> 10 MHz");
    has(s, "Elapsed since clock change (ms): 8"); has(s, "A5: 0x11223344");
    has(s, "Heap poisoning: light"); has(s, "Task watchdog: configured and initialized");
    has(s, "MEPC flash readback after reboot (4 bytes, little-endian): 0xF4634405");
    has(s, "MTVAL XOR flash readback (32 bits): 0x00000002");
    has(s, "Fault firmware ELF SHA256: 00010203");
    assert(reads == 1 && lookups == 2);
    unsigned previous = reads;
    has(report(1), "not a readable running-app flash range");
    has(report(SOC_IROM_HIGH), "not a readable running-app flash range");
    has(report(virtualBase - 2), "not a readable running-app flash range");
    has(report(virtualBase + partition.size), "not a readable running-app flash range");
    has(report(virtualBase + 1), "not a readable running-app flash range");
    assert(reads == previous);
    // Mapped range at partition boundary can still safely read just two bytes.
    has(report(virtualBase + partition.size - 2), "(2 bytes, little-endian): 0x00004405");
    assert(reads == previous + 1);
    contiguous = false; previous = reads;
    has(report(), "not a readable running-app flash range"); assert(reads == previous);
    contiguous = true; mappingGood = false;
    has(report(), "not a readable running-app flash range"); assert(reads == previous);
    mappingGood = true; hasPartition = false;
    has(report(), "not a readable running-app flash range"); assert(reads == previous);
    hasPartition = true; readsGood = false;
    has(report(), "not a readable running-app flash range"); readsGood = true;
    app.app_elf_sha256[0] ^= 1; previous = reads;
    has(report(), "identity unknown or changed"); assert(reads == previous);
    app.app_elf_sha256[0] ^= 1;
    assert(report(virtualBase, 5).find("MEPC flash readback") == std::string::npos);
    has(report(virtualBase, 2, 0), "MTVAL is zero");
    now = 3000000; clockChangeStarted(160, 10);
    capture(f); s = report(); has(s, "CPU clock source: PLL");
    has(s, "PLL CPU MHz: 160"); has(s, "Clock change result: incomplete");
    assert(s.find("Elapsed since clock change") == std::string::npos);
    now = 3001000; clockChangeFinished(false); now = 3005000;
    capture(f); has(report(), "Clock change result: failed");
    has(report(), "Elapsed since clock change (ms): 4");
    live.phase = Phase::RecordingStart; capture(f); has(report(), "interrupted while recording start");
    live.phase = Phase::RecordingEnd; capture(f); has(report(), "Clock change result: incomplete");
    clear(); assert(report().empty());
}
'''

with tempfile.TemporaryDirectory(prefix="c3-crash-diagnostics-") as directory:
    path = Path(directory)
    for name, contents in STUBS.items():
        file = path / name
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_text(contents)
    (path / "test.cpp").write_text(HARNESS)
    subprocess.run([
        "c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
        "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
        "-I", str(path), "-I", str(ROOT / "lib/hal"),
        str(path / "test.cpp"), "-o", str(path / "test"),
    ], check=True)
    subprocess.run([str(path / "test")], check=True)
print("C3 retained diagnostics, transition phases, register capture and bounded flash readback passed (ASan/UBSan)")
