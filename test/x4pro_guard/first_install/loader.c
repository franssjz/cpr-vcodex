// Host adapters for selected ESP-IDF bootloader functions, never linked into the app.
// The only writable storage is two simulated otadata sectors in this process.
#include <assert.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <zlib.h>

#define ESP_LOGD(...)
#define ESP_LOGI(...)
#define ESP_LOGW(...)
#define ESP_LOGE(...)
#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_NOT_FOUND (-2)
#define FACTORY_INDEX (-1)
#define TEST_APP_INDEX (-2)
#define INVALID_INDEX (-99)
#define SPI_SEC_SIZE 4096
#define FLASH_SECTOR_SIZE SPI_SEC_SIZE
#define MAX_OTA_SLOTS 16
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

typedef int esp_err_t;
typedef struct {
  uint32_t offset, size;
} esp_partition_pos_t;
typedef struct {
  esp_partition_pos_t ota_info, factory, test, ota[MAX_OTA_SLOTS];
  unsigned app_count;
} bootloader_state_t;
typedef struct {
  int slot;
} esp_image_metadata_t;
static bootloader_state_t board = {
    .ota_info = {0xe000, 8192}, .ota = {{0x10000, 0x7e0000}, {0x7f0000, 0x7e0000}}, .app_count = 2};
static bool ota_has_initial_contents;
static unsigned char* sectors;
static int readable, fault, result;
static jmp_buf done;

static uint32_t esp_rom_crc32_le(uint32_t seed, const uint8_t* bytes, uint32_t n) { return crc32(seed, bytes, n); }
static bool esp_flash_encryption_enabled(void) { return false; }
static const void* bootloader_mmap(uint32_t offset, uint32_t size) {
  assert(offset == board.ota_info.offset && size == board.ota_info.size);
  return fault == 1 ? NULL : sectors;
}
static void bootloader_munmap(const void* p) { assert(p == sectors); }
static int bootloader_flash_erase_sector(unsigned n) {
  assert(n == 14 || n == 15);
  if (fault == 2) return ESP_FAIL;
  memset(sectors + (n - 14) * 4096, 0xff, 4096);
  if (fault == 3) longjmp(done, 1);
  return ESP_OK;
}
static int bootloader_flash_write(unsigned offset, const void* data, size_t n, bool encrypted) {
  assert(!encrypted && n == 32 && (offset == 0xe000 || offset == 0xf000));
  memcpy(sectors + offset - 0xe000, data, fault == 4 ? 28 : n);
  if (fault == 4) longjmp(done, 1);
  return ESP_OK;
}
// Image acceptance is an explicit input. No attempt to model Xtensa, keys or fuses.
static bool try_load_partition(const esp_partition_pos_t* p, esp_image_metadata_t* image) {
  if (!p->size) return false;
  image->slot = p->offset == board.ota[0].offset ? 0 : 1;
  assert(p->offset == board.ota[image->slot].offset && p->size == board.ota[image->slot].size);
  return (readable & (1 << image->slot)) != 0;
}
static void load_image(esp_image_metadata_t* image) {
  result = image->slot;
  longjmp(done, 1);
}
static void bootloader_reset(void) {
  result = -1;
  longjmp(done, 1);
}

// Generated in a temporary directory from the locally installed SDK.
#include "idf_selection.inc"
_Static_assert(sizeof(esp_ota_select_entry_t) == 32, "unexpected otadata format");

int boot_once(unsigned char* data, int mask, int injection, unsigned size) {
  board.ota[0].size = board.ota[1].size = size;
  board.ota[1].offset = board.ota[0].offset + size;
  sectors = data;
  readable = mask;
  fault = injection;
  result = -3;  // interrupted while changing the selection record
  ota_has_initial_contents = false;
  if (!setjmp(done)) {
    int index = bootloader_utility_get_selected_boot_partition(&board);
    if (index == INVALID_INDEX) return -2;
    bootloader_utility_load_boot_image(&board, index);
  }
  return result;
}
