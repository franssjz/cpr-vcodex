#pragma once
#include <openssl/sha.h>

#include "platform.h"
using mbedtls_sha256_context = SHA256_CTX;
inline void mbedtls_sha256_clone(SHA256_CTX* dst, const SHA256_CTX* src) { *dst = *src; }
inline void mbedtls_sha256_init(SHA256_CTX*) {}
inline void mbedtls_sha256_free(SHA256_CTX*) {}
inline int mbedtls_sha256_starts(SHA256_CTX* c, int) { return fault == "sha-start" ? -1 : SHA256_Init(c) - 1; }
inline int mbedtls_sha256_update(SHA256_CTX* c, const void* p, size_t n) {
  return fault == "sha-feed" ? -1 : SHA256_Update(c, p, n) - 1;
}
inline int mbedtls_sha256_finish(SHA256_CTX* c, unsigned char* out) {
  return fault == "sha-finish" ? -1 : SHA256_Final(out, c) - 1;
}
