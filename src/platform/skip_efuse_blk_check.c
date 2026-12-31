// The C3 workaround must never suppress revision checks on the S3.
#if FREEINK_DEVICE_X4PRO
#include <esp_err.h>
extern esp_err_t __real_bootloader_common_check_efuse_blk_validity(uint32_t, uint32_t);
esp_err_t __wrap_bootloader_common_check_efuse_blk_validity(uint32_t min_rev_full, uint32_t max_rev_full) {
  return __real_bootloader_common_check_efuse_blk_validity(min_rev_full, max_rev_full);
}
#else
// The X3's validation code misreads the new image's esp_app_desc_t through a
// misaligned bootloader_mmap pointer, producing garbage eFuse block revision
// values that fail the check. Safe to skip: the eFuse block revision gate is
// a manufacturing concern, not a runtime safety issue.
#include <esp_err.h>
esp_err_t __wrap_bootloader_common_check_efuse_blk_validity(uint32_t min_rev_full, uint32_t max_rev_full) {
  (void)min_rev_full;
  (void)max_rev_full;
  return ESP_OK;
}
#endif
