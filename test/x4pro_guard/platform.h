#pragma once
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "esp_rom_crc.h"

#define CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE 1
#define CONFIG_APP_ROLLBACK_ENABLE 1
#define RTC_NOINIT_ATTR
constexpr int SPI_FLASH_SEC_SIZE = 4096;
constexpr int ESP_PARTITION_TYPE_APP = 0, ESP_PARTITION_TYPE_DATA = 1, ESP_PARTITION_SUBTYPE_DATA_OTA = 0;
constexpr int ESP_PARTITION_SUBTYPE_APP_OTA_0 = 16, ESP_PARTITION_SUBTYPE_APP_OTA_1 = 17;
constexpr int WIFI_PS_NONE = 0, WIFI_PS_MIN_MODEM = 1;
constexpr int ESP_OK = 0, LOW = 0, INPUT_PULLUP = 1;
constexpr size_t OTA_SIZE_UNKNOWN = SIZE_MAX;
using esp_err_t = int;
using esp_ota_handle_t = unsigned;
struct esp_partition_t {
  int type, subtype;
  uint32_t address, size;
  const char* label;
};
enum esp_ota_img_states_t {
  ESP_OTA_IMG_NEW,
  ESP_OTA_IMG_PENDING_VERIFY,
  ESP_OTA_IMG_VALID,
  ESP_OTA_IMG_INVALID,
  ESP_OTA_IMG_ABORTED,
  ESP_OTA_IMG_UNDEFINED = 0xffffffffu
};
enum Reset { ESP_RST_PANIC, ESP_RST_WDT, ESP_RST_INT_WDT, ESP_RST_TASK_WDT, ESP_RST_CPU_LOCKUP, ESP_RST_SW };
namespace BoardConfig {
struct Board {
  struct {
    int down;
  } input;
};
inline Board ACTIVE{{7}};
}  // namespace BoardConfig
struct esp_timer_create_args_t {
  void (*callback)(void*);
  const char* name;
};
using esp_timer_handle_t = void*;
struct Restart {};
inline unsigned ticks;
inline void (*timerCallback)(void*);
inline bool armed = false;
inline std::string fault;
inline std::vector<uint8_t> image, slots[2];
inline esp_partition_t table[] = {
    {0, 16, 0x10000, 0x7e0000, "app0"}, {0, 17, 0x7f0000, 0x7e0000, "app1"}, {1, 0, 0xe000, 0x2000, "otadata"}};
inline esp_ota_img_states_t states[] = {ESP_OTA_IMG_VALID, ESP_OTA_IMG_VALID};
inline int run = 0, boot = 0, begins = 0, commits = 0, aborts = 0, opens = 0, marks = 0, rejects = 0;
inline bool renamed = false;
inline void setLayout(unsigned size) {
  table[0].size = table[1].size = size;
  table[1].address = size + 0x10000;
}
inline unsigned holdMs = 0;
inline std::vector<uint8_t> sidecar;
inline const uint8_t* bootSectors = nullptr;
inline uint8_t* stateAddress = nullptr;
inline void esp_restart() { throw Restart{}; }
inline Reset esp_reset_reason() { return ESP_RST_PANIC; }
inline int esp_timer_create(const esp_timer_create_args_t* a, void** timer) {
  timerCallback = a->callback;
  *timer = &armed;
  return 0;
}
inline int esp_timer_start_once(void*, uint64_t us) {
  assert(us == 90000000);
  armed = true;
  return 0;
}
inline void esp_timer_stop(void*) { armed = false; }
inline void esp_timer_delete(void*) {}
inline void pinMode(int, int) {}
inline int digitalRead(int pin) {
  assert(pin == 7);
  if (fault == "bounce" && ticks > 6540) return LOW;
  return ticks < (fault == "rescue" ? 3200 : holdMs) ? LOW : 1;
}
inline unsigned millis() { return ticks; }
inline void delay(unsigned n) { ticks += n; }
inline void esp_wifi_set_ps(int) {}
inline const char* esp_err_to_name(int) { return "error"; }
inline const esp_partition_t* esp_ota_get_running_partition() { return &table[run]; }
inline const esp_partition_t* esp_ota_get_boot_partition() { return &table[boot]; }
inline const esp_partition_t* esp_partition_find_first(int, int, const char*) { return &table[2]; }
inline int esp_ota_get_app_partition_count() { return fault == "third" ? 3 : 2; }
inline const esp_partition_t* esp_ota_get_next_update_partition(const esp_partition_t*) {
  return &table[fault == "alias" ? run : 1 - run];
}
inline int esp_ota_get_state_partition(const esp_partition_t* p, esp_ota_img_states_t* s) {
  if (fault == "metadata" || (fault == "confirm-read" && marks > 0)) return -1;
  *s = states[p - table];
  return ESP_OK;
}
inline bool esp_ota_check_rollback_is_possible() { return states[1 - run] == ESP_OTA_IMG_VALID; }
inline int esp_ota_mark_app_valid_cancel_rollback() {
  ++marks;
  if (fault == "confirm") return -1;
  states[run] = ESP_OTA_IMG_VALID;
  if (stateAddress) std::memcpy(stateAddress, &states[run], 4);
  return 0;
}
inline int esp_ota_mark_app_invalid_rollback() {
  assert(esp_ota_check_rollback_is_possible());
  if (fault == "return-write") return -1;
  ++rejects;
  states[run] = ESP_OTA_IMG_INVALID;
  boot = 1 - run;
  return ESP_OK;
}
inline int esp_ota_mark_app_invalid_rollback_and_reboot() {
  ++rejects;
  assert(states[run] == ESP_OTA_IMG_PENDING_VERIFY && esp_ota_check_rollback_is_possible());
  states[run] = ESP_OTA_IMG_ABORTED;
  boot = 1 - run;
  esp_restart();
  return -1;
}
inline int esp_partition_read(const esp_partition_t* p, size_t off, void* dst, size_t len) {
  if (p == &table[2]) {
    assert((off == 0 || off == 4096) && len == 32);
    if (fault == "selector-read") return -1;
    if (bootSectors) {
      std::memcpy(dst, bootSectors + off, len);
      return ESP_OK;
    }
    const int slot = off ? 1 : 0;
    uint32_t seq = slot == run ? 43 + run : 42 + run;
    if (fault == "duplicate" && slot != run) seq = 41 + run;
    if (fault == "future" && slot != run) seq += 2;
    if (fault == "changed" && slot == run) seq += 2;
    uint32_t record[8] = {seq, 0, 0, 0, 0, 0, static_cast<uint32_t>(states[slot]), 0};
    record[7] = esp_rom_crc32_le(UINT32_MAX, reinterpret_cast<const uint8_t*>(&seq), 4);
    if (fault == "selector-crc" || (fault == "late-crc" && marks > 0)) record[7] ^= 1;
    std::memcpy(dst, record, len);
    return 0;
  }
  if (p == &table[1 - run]) {
    // Split the tag across reads. Model only a loadable S3 image, never
    // grant an identity just because IDF accepted the chip and its checksum.
    if (fault == "backup-read") return -1;
    uint8_t bytes[544]{0xe9, 1};
    bytes[12] = fault == "backup-chip" ? 5 : 9;
    bytes[23] = 1;
    bytes[29] = 2;
    if (fault == "backup-length") bytes[31] = 1;
    constexpr char tag[] = "CROSSPOINT-BOARD-V1:x4pro;";
    std::memcpy(bytes + 280, tag, sizeof(tag));
    if (fault == "backup-board") bytes[300] = 'z';
    if (fault == "backup-legacy") bytes[280] = 0;
    if (fault == "backup-duplicate") std::memcpy(bytes + 400, tag, sizeof(tag));
    if (off + len > sizeof(bytes)) return -1;
    std::memcpy(dst, bytes + off, len);
    return 0;
  }
  if (p == &table[run] && off == 23 && len == 1) {
    *static_cast<uint8_t*>(dst) = fault == "running-no-hash" ? 0 : 1;
    return ESP_OK;
  }
  assert(p == &table[run] && off == 12 && len == 2);
  uint16_t chip = 9;
  std::memcpy(dst, &chip, 2);
  return 0;
}
int esp_partition_get_sha256(const esp_partition_t*, uint8_t*);
int esp_ota_begin(const esp_partition_t*, size_t, esp_ota_handle_t*);
int esp_ota_write(esp_ota_handle_t, const void*, size_t);
int esp_ota_end(esp_ota_handle_t);
int esp_ota_set_boot_partition(const esp_partition_t*);
inline int esp_ota_abort(esp_ota_handle_t) {
  ++aborts;
  return 0;
}
class Stream {};
inline std::vector<uint8_t> stage;
inline bool stageExists = false;
struct HalFile {
  size_t pos = 0;
  bool rewound = false, staged = false, writer = false, checksum = false;
  explicit operator bool() const { return true; }
  size_t fileSize() const { return checksum ? sidecar.size() : staged ? stage.size() : image.size(); }
  size_t fileSize64() const { return fileSize() + (rewound && fault == "swap-size"); }
  bool seek(size_t offset) {
    rewound = true;
    pos = offset;
    return fault != "seek";
  }
  int read(void* buf, size_t n) {
    if (pos + n > fileSize() || (fault == "read" && rewound && pos >= 8192)) return -1;
    std::memcpy(buf, (checksum ? sidecar : staged ? stage : image).data() + pos, n);
    pos += n;
    return n;
  }
  size_t write(const uint8_t* data, size_t n) {
    assert(writer && !begins);
    if (fault == "full" && stage.size() > 9000) return n - 1;
    stage.insert(stage.end(), data, data + n);
    return n;
  }
  bool close() { return !writer || fault != "close"; }
};
void replaceStagedImage();
struct Card {
  bool begin() { return true; }
  bool ready() { return true; }
  bool ensureDirectoryExists(const char*) { return fault != "no-dir"; }
  bool exists(const char* name) {
    if (std::string(name) == "/candidate.bin.sha256") return !sidecar.empty();
    return std::string(name) == "/CPR-X4PRO-RECOVERY.bin" && !renamed;
  }
  bool rename(const char*, const char*) {
    renamed = true;
    return true;
  }
  bool openFileForRead(const char*, const char* path, HalFile& file) {
    if (std::string(path) == "/candidate.bin.sha256") {
      file.checksum = true;
      return true;
    }
    ++opens;
    file.staged = std::string(path) == "/.crosspoint/.x4pro-ota.part";
    if (file.staged) {
      assert(stageExists);
      if (fault == "replaced") replaceStagedImage();
      if (fault == "missing") return false;
    }
    return true;
  }
  bool openFileForWrite(const char*, const char* path, HalFile& file) {
    assert(std::string(path) == "/.crosspoint/.x4pro-ota.part" && !begins);
    if (fault == "read-only") return false;
    stage.clear();
    file.writer = stageExists = true;
    return true;
  }
  bool remove(const char* path) {
    assert(stageExists && std::string(path) == "/.crosspoint/.x4pro-ota.part");
    stageExists = false;
    return true;
  }
};
inline Card Storage;
