#pragma once
#include "platform.h"
inline std::vector<uint8_t> proofs[2];
class Preferences {
 public:
  bool begin(const char* name, bool) {
    assert(std::string(name) == "cpr-pro");
    return fault != "no-nvs";
  }
  void end() {}
  size_t getBytesLength(const char* key) { return proofs[index(key)].size(); }
  size_t getBytes(const char* key, void* dest, size_t len) {
    auto& src = proofs[index(key)];
    if (len != src.size() || fault == "receipt-read") return 0;
    std::memcpy(dest, src.data(), len);
    return len;
  }
  size_t putBytes(const char* key, const void* src, size_t len) {
    if (fault == "receipt-write") return 0;
    const auto* raw = static_cast<const uint8_t*>(src);
    proofs[index(key)].assign(raw, raw + len);
    return len;
  }

 private:
  static unsigned index(const char* key) {
    assert(std::string(key) == "trial0" || std::string(key) == "trial1");
    return key[5] - '0';
  }
};
