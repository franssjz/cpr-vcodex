#pragma once

#if FREEINK_DEVICE_X4PRO && !defined(SIMULATOR)
#include <esp_ota_ops.h>
#include <esp_rom_crc.h>

#include "OtaBootSwitch.h"
#include "util/ProBoot.h"

// Recognize complete pairs only. Never change the installed layout. Never erase the
// fallback while the running image is still on probation or a boot is staged.
namespace ProOta {
inline bool stockSlot(const esp_partition_t* p) {
  if (!p || p->type != ESP_PARTITION_TYPE_APP || (p->size != 0x7e0000 && p->size != 0x640000)) return false;
  return (p->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0 && p->address == 0x10000) ||
         (p->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1 && p->address == 0x10000 + p->size);
}

// Read both selectors. The IDF state getter alone can return the first of
// two records for the same slot. Never guess which sector is the backup.
struct Selection {
  uint32_t sequence = 0;
  esp_ota_img_states_t state{};
  uint32_t previousValid = 0;
};

inline bool inspect(Selection& selection) {
  const auto* run = esp_ota_get_running_partition();
  const auto* dest = esp_ota_get_next_update_partition(nullptr);
  const auto* boot = esp_ota_get_boot_partition();
  const auto* data = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, nullptr);
  selection = {};
  if (!stockSlot(run) || !stockSlot(dest) || run->address == dest->address || !stockSlot(boot) ||
      run->size != dest->size || boot->size != run->size || boot->address != run->address ||
      esp_ota_get_app_partition_count() != 2 || !data || data->address != 0xe000 || data->size != 0x2000 ||
      esp_ota_get_state_partition(run, &selection.state) != ESP_OK)
    return false;
  uint32_t previous = 0;
  for (unsigned i = 0; i < 2; ++i) {
    ota_boot::SelectEntry entry{};
    if (esp_partition_read(data, 4096 * i, &entry, sizeof(entry)) != ESP_OK) return false;
    const uint32_t seq = entry.ota_seq;
    if (seq == UINT32_MAX && entry.crc == UINT32_MAX && entry.ota_state == UINT32_MAX) continue;
    if (!seq || seq >= UINT32_MAX - 1 ||
        entry.crc != esp_rom_crc32_le(UINT32_MAX, reinterpret_cast<const uint8_t*>(&entry), sizeof(seq)))
      return false;
    if ((seq - 1) % 2 == static_cast<unsigned>(run->subtype - ESP_PARTITION_SUBTYPE_APP_OTA_0)) {
      if (selection.sequence || entry.ota_state != static_cast<uint32_t>(selection.state)) return false;
      selection.sequence = seq;
    } else if (entry.ota_state != ESP_OTA_IMG_ABORTED && entry.ota_state != ESP_OTA_IMG_INVALID) {
      if (entry.ota_state != ESP_OTA_IMG_VALID) return false;
      previous = seq;
    }
  }
  selection.previousValid = previous;
  return selection.sequence > previous;
}

// Verify the actual running image before accepting it or consuming its
// fallback. A successful boot alone does not establish image integrity.
inline bool runningImageValid() {
  const auto* run = esp_ota_get_running_partition();
  uint8_t hashAppended = 0;
  uint8_t digest[32];
  return stockSlot(run) && esp_partition_read(run, 23, &hashAppended, 1) == ESP_OK && hashAppended == 1 &&
         esp_partition_get_sha256(run, digest) == ESP_OK;
}

inline bool canWrite(const esp_partition_t* dest) {
  Selection selection;
  return stockSlot(dest) && inspect(selection) && selection.state == ESP_OTA_IMG_VALID &&
         dest == esp_ota_get_next_update_partition(nullptr) && ProBoot::authorized(selection.sequence);
}
}  // namespace ProOta
#endif
