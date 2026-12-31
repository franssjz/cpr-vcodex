#include "FirmwareFlasher.h"

#include <Arduino.h>
#include <HalStorage.h>
#include <Logging.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <mbedtls/sha256.h>
#include <spi_flash_mmap.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <utility>

#include "FirmwareBoardTag.h"
#include "OtaBootSwitch.h"
#include "ProOta.h"
#include "util/ProBoot.h"

namespace firmware_flash {

namespace {
constexpr uint8_t ESP_IMAGE_MAGIC = 0xE9;
constexpr size_t MIN_FIRMWARE_SIZE = 64 * 1024;
constexpr size_t SEC = SPI_FLASH_SEC_SIZE;  // 4 KiB
constexpr size_t BLK = 64 * 1024;           // 64 KiB block-erase granularity
constexpr size_t CHUNK = 4096;
constexpr size_t SHA_TRAILER = 32;
constexpr uint8_t CHECKSUM_SEED = 0xEF;
constexpr size_t HEADER_SIZE = 24;
constexpr size_t SEG_HEADER_SIZE = 8;
}  // namespace

const char* resultName(Result r) {
  switch (r) {
    case Result::OK:
      return "OK";
    case Result::OPEN_FAIL:
      return "OPEN_FAIL";
    case Result::TOO_SMALL:
      return "TOO_SMALL";
    case Result::TOO_LARGE:
      return "TOO_LARGE";
    case Result::BAD_MAGIC:
      return "BAD_MAGIC";
    case Result::BAD_SEGMENTS:
      return "BAD_SEGMENTS";
    case Result::BAD_CHECKSUM:
      return "BAD_CHECKSUM";
    case Result::BAD_SHA:
      return "BAD_SHA";
    case Result::BAD_CHIP:
      return "BAD_CHIP";
    case Result::WRONG_BOARD:
      return "WRONG_BOARD";
    case Result::BAD_SIZE:
      return "BAD_SIZE";
    case Result::NO_PARTITION:
      return "NO_PARTITION";
    case Result::OOM:
      return "OOM";
    case Result::READ_FAIL:
      return "READ_FAIL";
    case Result::ERASE_FAIL:
      return "ERASE_FAIL";
    case Result::WRITE_FAIL:
      return "WRITE_FAIL";
    case Result::OTADATA_FAIL:
      return "OTADATA_FAIL";
  }
  return "?";
}

uint16_t runningPartitionChipId() {
  // esp_partition_read hits SPI flash; cache the running slot's chip_id so we
  // only pay that cost once per boot. The running image is immutable at
  // runtime, so a function-local static is safe here.
  static uint16_t cached = [] {
    const esp_partition_t* run = esp_ota_get_running_partition();
    if (!run) return static_cast<uint16_t>(0xFFFF);
    uint16_t id = 0xFFFF;
    // chip_id sits at offset 12 of esp_image_header_t. memcpy target is a
    // uint16_t local, so RISC-V alignment is guaranteed.
    if (esp_partition_read(run, 12, &id, sizeof(id)) != ESP_OK) return static_cast<uint16_t>(0xFFFF);
    return id;
  }();
  return cached;
}

namespace {
// Stream `length` bytes from `file` starting at the current read offset, feeding them through
// both the XOR-checksum and SHA256 accumulators. Used by validateImageFile so the whole image
// is verified end-to-end without holding it in RAM (ESP32-C3 only has ~380 KB).
Result feedHashAndChecksum(HalFile& file, size_t length, uint8_t* xorAccum, mbedtls_sha256_context* sha, uint8_t* buf,
                           board_tag::Scanner* tagScanner) {
  size_t remaining = length;
  while (remaining > 0) {
    const size_t want = std::min<size_t>(CHUNK, remaining);
    const int got = file.read(buf, want);
    if (got <= 0 || static_cast<size_t>(got) != want) return Result::READ_FAIL;
    if (sha && mbedtls_sha256_update(sha, buf, want) != 0) return Result::BAD_SHA;
    if (tagScanner) tagScanner->feed(buf, want);
    if (xorAccum) {
      uint8_t acc = *xorAccum;
      for (size_t i = 0; i < want; i++) acc ^= buf[i];
      *xorAccum = acc;
    }
    remaining -= want;
  }
  return Result::OK;
}
}  // namespace

static Result validateFile(const char* sdPath, size_t partitionSize, uint8_t* expectedHash, size_t* expectedSize,
                           HalFile* retain = nullptr) {
  HalFile file;
  if (!Storage.openFileForRead("FLASH", sdPath, file) || !file) {
    LOG_ERR("FLASH", "validate: open failed: %s", sdPath);
    return Result::OPEN_FAIL;
  }

#if FREEINK_DEVICE_X4PRO
  if (file.fileSize64() > 0x7e0000) return Result::TOO_LARGE;
#endif
  const size_t fileSize = file.fileSize();
  if (fileSize < MIN_FIRMWARE_SIZE) {
    LOG_ERR("FLASH", "validate: too small: %u", static_cast<unsigned>(fileSize));
    file.close();
    return Result::TOO_SMALL;
  }
  if (partitionSize > 0 && fileSize > partitionSize) {
    LOG_ERR("FLASH", "validate: too large: %u > %u", static_cast<unsigned>(fileSize),
            static_cast<unsigned>(partitionSize));
    file.close();
    return Result::TOO_LARGE;
  }

  uint8_t header[HEADER_SIZE];
  if (file.read(header, HEADER_SIZE) != static_cast<int>(HEADER_SIZE)) {
    LOG_ERR("FLASH", "validate: header read failed");
    file.close();
    return Result::READ_FAIL;
  }
  if (header[0] != ESP_IMAGE_MAGIC) {
    LOG_ERR("FLASH", "validate: bad magic 0x%02X", header[0]);
    file.close();
    return Result::BAD_MAGIC;
  }
  // Reject an image built for a different MCU family before it can brick the
  // device. chip_id lives at esp_image_header_t offset 12; compare it against
  // the running slot's own chip_id (self-describing, no chip enumeration).
  uint16_t imageChip;
  std::memcpy(&imageChip, header + 12, sizeof(imageChip));
  const uint16_t deviceChip = runningPartitionChipId();
  if (deviceChip != 0xFFFF && imageChip != deviceChip) {
    LOG_ERR("FLASH", "validate: wrong chip: image=0x%04X device=0x%04X", imageChip, deviceChip);
    file.close();
    return Result::BAD_CHIP;
  }
  const uint8_t segCount = header[1];
  const bool hashAppended = header[23] != 0;
#if FREEINK_DEVICE_X4PRO
  if (deviceChip != 9 || imageChip != 9) return Result::BAD_CHIP;
  if (header[23] != 1) return Result::BAD_SHA;
  if (!segCount || segCount > 16) return Result::BAD_SEGMENTS;
#endif

  auto buf = std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[CHUNK]);
  if (!buf) {
    file.close();
    return Result::OOM;
  }

  mbedtls_sha256_context shaCtx;
  mbedtls_sha256_init(&shaCtx);
  if (mbedtls_sha256_starts(&shaCtx, 0) != 0 || mbedtls_sha256_update(&shaCtx, header, HEADER_SIZE) != 0) {
    mbedtls_sha256_free(&shaCtx);
    return Result::BAD_SHA;
  }

  uint8_t xorAccum = CHECKSUM_SEED;
  size_t pos = HEADER_SIZE;
  // Board tag: scanned from the same segment stream the hash pass already
  // reads. X4 Pro requires a positive match even on an untagged image.
  board_tag::Scanner tagScanner;

  for (uint8_t i = 0; i < segCount; i++) {
    if (pos + SEG_HEADER_SIZE > fileSize) {
      LOG_ERR("FLASH", "validate: seg %u header overruns EOF at %u", i, static_cast<unsigned>(pos));
      mbedtls_sha256_free(&shaCtx);
      file.close();
      return Result::BAD_SEGMENTS;
    }
    uint8_t segHdr[SEG_HEADER_SIZE];
    if (file.read(segHdr, SEG_HEADER_SIZE) != static_cast<int>(SEG_HEADER_SIZE)) {
      mbedtls_sha256_free(&shaCtx);
      file.close();
      return Result::READ_FAIL;
    }
    if (mbedtls_sha256_update(&shaCtx, segHdr, SEG_HEADER_SIZE) != 0) {
      mbedtls_sha256_free(&shaCtx);
      return Result::BAD_SHA;
    }
    pos += SEG_HEADER_SIZE;

    uint32_t dataLen;
    std::memcpy(&dataLen, segHdr + 4, sizeof(dataLen));
#if FREEINK_DEVICE_X4PRO
    if ((dataLen & 3) || (!i && dataLen < 256) || dataLen > fileSize - pos) {
#else
    if (pos + dataLen > fileSize) {
#endif
      LOG_ERR("FLASH", "validate: seg %u data overruns EOF (%u + %u > %u)", i, static_cast<unsigned>(pos),
              static_cast<unsigned>(dataLen), static_cast<unsigned>(fileSize));
      mbedtls_sha256_free(&shaCtx);
      file.close();
      return Result::BAD_SEGMENTS;
    }

    const Result feedRes = feedHashAndChecksum(file, dataLen, &xorAccum, &shaCtx, buf.get(), &tagScanner);
    if (feedRes != Result::OK) {
      mbedtls_sha256_free(&shaCtx);
      file.close();
      return feedRes;
    }
    pos += dataLen;
  }

#if FREEINK_DEVICE_X4PRO
  if (!tagScanner.matched()) {
#else
  if (tagScanner.mismatch()) {
#endif
    LOG_ERR("FLASH", "validate: wrong board: image=%s device=%.*s", tagScanner.foundName(),
            static_cast<int>(board_tag::boardNameLen()), board_tag::boardName());
    mbedtls_sha256_free(&shaCtx);
    file.close();
    return Result::WRONG_BOARD;
  }

  // pad_end is the 16-byte aligned offset at which the checksum byte sits at pad_end - 1.
  const size_t padEnd = (pos + 16) & ~static_cast<size_t>(15);
  const size_t expectedTotal = padEnd + (hashAppended ? SHA_TRAILER : 0);
  if (expectedTotal != fileSize) {
    LOG_ERR("FLASH", "validate: size mismatch body+pad=%u sha=%u expected=%u actual=%u", static_cast<unsigned>(padEnd),
            static_cast<unsigned>(hashAppended ? SHA_TRAILER : 0), static_cast<unsigned>(expectedTotal),
            static_cast<unsigned>(fileSize));
    mbedtls_sha256_free(&shaCtx);
    file.close();
    return Result::BAD_SIZE;
  }

  // Read the padding bytes (which include the stored checksum at the last byte) into the SHA stream.
  const size_t padLen = padEnd - pos;
  uint8_t padBuf[16];
  if (padLen > sizeof(padBuf)) {
    mbedtls_sha256_free(&shaCtx);
    file.close();
    return Result::BAD_SIZE;
  }
  if (padLen > 0 && file.read(padBuf, padLen) != static_cast<int>(padLen)) {
    mbedtls_sha256_free(&shaCtx);
    file.close();
    return Result::READ_FAIL;
  }
  if (mbedtls_sha256_update(&shaCtx, padBuf, padLen) != 0) {
    mbedtls_sha256_free(&shaCtx);
    return Result::BAD_SHA;
  }

  const uint8_t storedChecksum = padBuf[padLen - 1];
  if ((xorAccum & 0xFF) != storedChecksum) {
    LOG_ERR("FLASH", "validate: checksum mismatch computed=0x%02X stored=0x%02X", xorAccum, storedChecksum);
    mbedtls_sha256_free(&shaCtx);
    file.close();
    return Result::BAD_CHECKSUM;
  }

  if (hashAppended) {
    uint8_t computed[SHA_TRAILER];
    uint8_t stored[SHA_TRAILER];
    if (file.read(stored, SHA_TRAILER) != static_cast<int>(SHA_TRAILER)) {
      mbedtls_sha256_free(&shaCtx);
      file.close();
      return Result::READ_FAIL;
    }
#if FREEINK_DEVICE_X4PRO
    // Optional sidecar for offline installs. A checksum on removable media
    // detects accidental mixups, it cannot authenticate the publisher.
    if (std::strcmp(sdPath, "/.crosspoint/.x4pro-ota.part") != 0) {
      const auto* original = std::strcmp(sdPath, "/CPR-X4PRO-RECOVERY.used") == 0 ? "/CPR-X4PRO-RECOVERY.bin" : sdPath;
      const std::string sidecar = std::string(original) + ".sha256";
      if (Storage.exists(sidecar.c_str())) {
        HalFile sum;
        uint8_t text[66], digest[32]{};
        const bool opened = Storage.openFileForRead("FLASH", sidecar.c_str(), sum) && sum;
        const auto size = opened ? sum.fileSize64() : 0;
        if (size < 64 || size > sizeof(text) || sum.read(text, size) != static_cast<int>(size) ||
            (size == 65 && text[64] != '\n') || (size == 66 && (text[64] != '\r' || text[65] != '\n'))) {
          mbedtls_sha256_free(&shaCtx);
          return Result::BAD_SHA;
        }
        mbedtls_sha256_context full;
        mbedtls_sha256_init(&full);
        mbedtls_sha256_clone(&full, &shaCtx);
        bool valid =
            mbedtls_sha256_update(&full, stored, sizeof(stored)) == 0 && mbedtls_sha256_finish(&full, digest) == 0;
        mbedtls_sha256_free(&full);
        constexpr char hex[] = "0123456789abcdef";
        for (size_t i = 0; i < 64; ++i) {
          const auto c = text[i];
          const int nibble = (digest[i / 2] >> ((i % 2) ? 0 : 4)) & 15;
          if ((c >= 'A' && c <= 'F' ? c + 32 : c) != hex[nibble]) valid = false;
        }
        if (!valid) {
          mbedtls_sha256_free(&shaCtx);
          return Result::BAD_SHA;
        }
      }
    }
#endif
    if (mbedtls_sha256_finish(&shaCtx, computed) != 0) {
      mbedtls_sha256_free(&shaCtx);
      return Result::BAD_SHA;
    }
    if (expectedHash) std::memcpy(expectedHash, computed, SHA_TRAILER);
    if (std::memcmp(computed, stored, SHA_TRAILER) != 0) {
      LOG_ERR("FLASH", "validate: SHA256 mismatch");
      mbedtls_sha256_free(&shaCtx);
      file.close();
      return Result::BAD_SHA;
    }
  }

  mbedtls_sha256_free(&shaCtx);
#if FREEINK_DEVICE_X4PRO
  if (retain) {
    if (!file.seek(0)) return Result::READ_FAIL;
    *retain = std::move(file);
  } else
#endif
  {
    file.close();
  }
  if (expectedSize) *expectedSize = fileSize;
  return Result::OK;
}

Result validateImageFile(const char* sdPath, size_t partitionSize) {
  return validateFile(sdPath, partitionSize, nullptr, nullptr);
}

static Result install(const char* sdPath, ProgressCb onProgress, void* ctx, bool alreadyValidated, size_t downloadSize,
                      const uint8_t* downloadHash) {
  // Resolve destination first so we can size-check during validation. The full image-integrity
  // pass below verifies header, segment table, XOR checksum and SHA256 trailer end-to-end before
  // we touch otadata, so a truncated/corrupted .bin can never become the next boot target.
  const esp_partition_t* dest = esp_ota_get_next_update_partition(nullptr);
  if (!dest) {
    LOG_ERR("FLASH", "no next-update partition");
    return Result::NO_PARTITION;
  }

#if FREEINK_DEVICE_X4PRO
  // Recheck even after confirmation. The removable card can change between
  // opens. Bind the readback from flash to the exact image we checked.
  (void)alreadyValidated;
  uint8_t expected[SHA_TRAILER]{};
  size_t checkedSize = 0;
  if (!ProOta::canWrite(dest)) return Result::NO_PARTITION;
  HalFile file;
  const auto checked = validateFile(sdPath, dest->size, expected, &checkedSize, &file);
  if (checked != Result::OK) return checked;
  if (downloadHash && (downloadSize != checkedSize || std::memcmp(downloadHash, expected, SHA_TRAILER) != 0))
    return Result::BAD_SHA;
#else
  // When the caller already ran validateImageFile() against this same partition
  // size (e.g. SdFirmwareUpdateActivity validates before the confirmation
  // prompt), skip the redundant integrity scan. We still keep the partition
  // lookup so the rest of the flashing path stays unchanged.
  if (!alreadyValidated) {
    const Result validateRes = validateImageFile(sdPath, dest->size);
    if (validateRes != Result::OK) {
      LOG_ERR("FLASH", "image validation failed: %s", resultName(validateRes));
      return validateRes;
    }
  }

  HalFile file;
  if (!Storage.openFileForRead("FLASH", sdPath, file) || !file) {
    LOG_ERR("FLASH", "open failed: %s", sdPath);
    return Result::OPEN_FAIL;
  }
#endif

  const size_t firmwareSize = file.fileSize();
  LOG_INF("FLASH", "src=%s size=%u dest=%s @0x%x partsize=%u", sdPath, static_cast<unsigned>(firmwareSize), dest->label,
          static_cast<unsigned>(dest->address), static_cast<unsigned>(dest->size));

  auto buffer = std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[CHUNK]);
  if (!buffer) {
    LOG_ERR("FLASH", "OOM");
    file.close();
    return Result::OOM;
  }

#if FREEINK_DEVICE_X4PRO
  if (file.fileSize64() != checkedSize || firmwareSize != checkedSize) return Result::BAD_SIZE;
  if (!ProOta::runningImageValid()) return Result::BAD_SHA;
  if (!ProOta::canWrite(dest)) return Result::NO_PARTITION;
  esp_ota_handle_t handle{};
  if (esp_ota_begin(dest, firmwareSize, &handle) != ESP_OK) return Result::ERASE_FAIL;
  for (size_t pos = 0; pos < firmwareSize;) {
    const size_t count = std::min(CHUNK, firmwareSize - pos);
    if (file.read(buffer.get(), count) != static_cast<int>(count)) {
      esp_ota_abort(handle);
      return Result::READ_FAIL;
    }
    if (esp_ota_write(handle, buffer.get(), count) != ESP_OK) {
      esp_ota_abort(handle);
      return Result::WRITE_FAIL;
    }
    pos += count;
    if (onProgress) onProgress(pos, firmwareSize, ctx);
    delay(1);
  }
  file.close();
  if (esp_ota_end(handle) != ESP_OK) return Result::WRITE_FAIL;
  uint8_t written[SHA_TRAILER]{};
  if (esp_partition_get_sha256(dest, written) != ESP_OK || std::memcmp(expected, written, sizeof(written)) != 0)
    return Result::BAD_SHA;
  if (!ProOta::canWrite(dest)) return Result::OTADATA_FAIL;
  const auto selected = esp_ota_set_boot_partition(dest);
  // Even an ambiguous selector write must prevent a second erase this boot.
  ProBoot::updateStaged();
  esp_ota_img_states_t state;
  if (selected != ESP_OK || esp_ota_get_boot_partition() != dest ||
      esp_ota_get_state_partition(dest, &state) != ESP_OK || state != ESP_OTA_IMG_NEW)
    return Result::OTADATA_FAIL;
#else
  // Interleave erase + write so the progress bar advances 0→100% smoothly
  // rather than stalling for several seconds during a single up-front erase.
  size_t streamPos = 0;
  size_t erasedUpto = 0;
  while (streamPos < firmwareSize) {
    if (streamPos >= erasedUpto) {
      size_t eraseLen = std::min<size_t>(BLK, dest->size - streamPos);
      eraseLen = (eraseLen + SEC - 1) & ~(SEC - 1);
      eraseLen = std::min<size_t>(eraseLen, dest->size - streamPos);
      if (esp_partition_erase_range(dest, streamPos, eraseLen) != ESP_OK) {
        LOG_ERR("FLASH", "erase @%u (len=%u) failed", static_cast<unsigned>(streamPos),
                static_cast<unsigned>(eraseLen));
        file.close();
        return Result::ERASE_FAIL;
      }
      erasedUpto = streamPos + eraseLen;
    }

    const size_t want = std::min<size_t>(CHUNK, firmwareSize - streamPos);
    const int read = file.read(buffer.get(), want);
    if (read <= 0 || static_cast<size_t>(read) != want) {
      LOG_ERR("FLASH", "read @%u: got=%d want=%u", static_cast<unsigned>(streamPos), read, static_cast<unsigned>(want));
      file.close();
      return Result::READ_FAIL;
    }
    if (esp_partition_write(dest, streamPos, buffer.get(), want) != ESP_OK) {
      LOG_ERR("FLASH", "write @%u failed", static_cast<unsigned>(streamPos));
      file.close();
      return Result::WRITE_FAIL;
    }
    streamPos += want;
    if (onProgress) onProgress(streamPos, firmwareSize, ctx);
    delay(1);
  }
  file.close();

  if (!ota_boot::switchTo(dest)) {
    LOG_ERR("FLASH", "otadata switch failed");
    return Result::OTADATA_FAIL;
  }
#endif
  return Result::OK;
}

Result flashFromSdPath(const char* path, ProgressCb progress, void* ctx, bool alreadyValidated) {
  return install(path, progress, ctx, alreadyValidated, 0, nullptr);
}

#if FREEINK_DEVICE_X4PRO
Result inspectProFile(const char* path, size_t limit, uint8_t digest[32], size_t& size) {
  if (!digest) return Result::BAD_SHA;
  return validateFile(path, limit, digest, &size);
}

Result flashStagedPro(const char* path, size_t size, const uint8_t* digest, ProgressCb progress, void* ctx) {
  if (!digest) return Result::BAD_SHA;
  return install(path, progress, ctx, false, size, digest);
}
#endif
}  // namespace firmware_flash
