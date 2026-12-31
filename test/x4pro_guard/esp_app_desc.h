#pragma once
#include <cstdint>
struct esp_app_desc_t {
  uint8_t app_elf_sha256[32];
};
inline esp_app_desc_t descriptor{{17}};
inline const esp_app_desc_t* esp_app_get_description() { return &descriptor; }
