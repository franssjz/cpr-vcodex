#include "ZipFile.h"

#include <HalStorage.h>
#include <InflateStream.h>
#include <Logging.h>

#include <algorithm>
#include <climits>
#include <cstring>
#include <memory>
#include <new>

struct ZipInflateCtx {
  HalFile* file = nullptr;
  size_t fileRemaining = 0;
  uint8_t* readBuf = nullptr;
  size_t readBufSize = 0;
};

namespace {
constexpr uint16_t ZIP_METHOD_STORED = 0;
constexpr uint16_t ZIP_METHOD_DEFLATED = 8;
// Central directory header excluding the filename, extra field, and comment.
constexpr size_t CENTRAL_HEADER_BYTES = 46;
constexpr uint32_t CENTRAL_HEADER_SIGNATURE = 0x02014b50;

uint16_t readLe16(const uint8_t* bytes) {
  uint16_t value;
  // memcpy to avoid unaligned access issues
  memcpy(&value, bytes, sizeof(value));
  return value;
}

uint32_t readLe32(const uint8_t* bytes) {
  uint32_t value;
  memcpy(&value, bytes, sizeof(value));
  return value;
}

// Short-lived cursor. Align SD reads to sectors and bypass buffering if the
// optional allocation fails. Each scan starts with an absolute seek.
class CentralDirCursor {
  static constexpr size_t capacity = 2048;
  HalFile& source;
  std::unique_ptr<uint8_t[]> buffer{new (std::nothrow) uint8_t[capacity]};
  uint32_t pos = 0;
  uint32_t base = 0;
  size_t valid = 0;

 public:
  explicit CentralDirCursor(HalFile& source) : source(source) {}
  bool seek(uint32_t offset) {
    pos = offset;
    return buffer || source.seek(pos);
  }
  bool seekCur(uint32_t bytes) { return bytes <= UINT32_MAX - pos && seek(pos + bytes); }
  int read(void* output, size_t count) {
    if (count > UINT32_MAX - pos) return -1;
    if (!buffer) {
      const int got = source.read(static_cast<uint8_t*>(output), count);
      if (got > 0) pos += got;
      return got;
    }
    size_t done = 0;
    while (done < count) {
      if (pos < base || pos - base >= valid) {
        base = pos & ~uint32_t{511};
        valid = 0;
        if (!source.seek(base)) break;
        const int got = source.read(buffer.get(), capacity);
        if (got <= 0 || static_cast<size_t>(got) <= pos - base) break;
        valid = static_cast<size_t>(got);
      }
      const size_t n = std::min<size_t>(count - done, valid - (pos - base));
      memcpy(static_cast<uint8_t*>(output) + done, buffer.get() + (pos - base), n);
      pos += n;
      done += n;
    }
    return static_cast<int>(done);
  }
};

// RAII zip: opens the zip if not already open, closes on destruction only if
// it performed the open.  Removes the wasOpen/close boilerplate from every method.
class ScopedOpenClose final {
 public:
  [[nodiscard]] explicit ScopedOpenClose(ZipFile& zf) : zf(zf), needsClose(!zf.isOpen()) {
    if (needsClose) ok = zf.open();
  }
  ~ScopedOpenClose() {
    if (needsClose && ok) zf.close();
  }
  ScopedOpenClose(const ScopedOpenClose&) = delete;
  ScopedOpenClose& operator=(const ScopedOpenClose&) = delete;
  ScopedOpenClose(ScopedOpenClose&&) = delete;
  ScopedOpenClose& operator=(ScopedOpenClose&&) = delete;
  explicit operator bool() const { return ok || !needsClose; }

 private:
  ZipFile& zf;
  bool needsClose = false;
  bool ok = true;  // true when zip was already open (no open() call needed)
};

size_t zipFillCallback(void* vctx, const uint8_t** data) {
  auto* ctx = static_cast<ZipInflateCtx*>(vctx);
  if (ctx->fileRemaining == 0) return 0;

  const size_t toRead = ctx->fileRemaining < ctx->readBufSize ? ctx->fileRemaining : ctx->readBufSize;
  const int result = ctx->file->read(ctx->readBuf, toRead);
  // HalFile::read() returns a negative int on error. Treat it as end-of-stream
  // rather than letting the negative-to-size_t conversion underflow fileRemaining
  // and report a huge bytesRead, which would have the inflate library read past
  // the end of readBuf.
  if (result < 0) {
    LOG_ERR("ZIP", "Failed to read compressed data: %d", result);
    return 0;
  }
  const size_t bytesRead = static_cast<size_t>(result);
  ctx->fileRemaining -= bytesRead;

  *data = ctx->readBuf;
  return bytesRead;
}
}  // namespace

bool ZipFile::loadAllFileStatSlims() {
  const ScopedOpenClose zip{*this};
  if (!zip) return false;

  if (!loadZipDetails()) return false;

  CentralDirCursor cursor(file);
  if (!cursor.seek(zipDetails.centralDirOffset)) return false;
  uint8_t header[CENTRAL_HEADER_BYTES];
  char itemName[256];
  fileStatSlimCache.clear();
  fileStatSlimCache.reserve(zipDetails.totalEntries);
  for (uint16_t entry = 0; entry < zipDetails.totalEntries; ++entry) {
    if (cursor.read(header, sizeof(header)) != sizeof(header) || readLe32(header) != CENTRAL_HEADER_SIGNATURE) {
      fileStatSlimCache.clear();
      return false;
    }
    const auto nameLen = readLe16(header + 28);
    uint32_t skip = readLe16(header + 30) + readLe16(header + 32);
    if (nameLen < sizeof(itemName)) {
      if (cursor.read(itemName, nameLen) != nameLen) {
        fileStatSlimCache.clear();
        return false;
      }
      itemName[nameLen] = 0;
      fileStatSlimCache.emplace(itemName, FileStatSlim{readLe16(header + 10), readLe32(header + 20),
                                                       readLe32(header + 24), readLe32(header + 42)});
    } else {
      skip += nameLen;
    }
    if (!cursor.seekCur(skip)) {
      fileStatSlimCache.clear();
      return false;
    }
  }

  // Set cursor to start of central directory for sequential access
  lastCentralDirPos = zipDetails.centralDirOffset;
  lastCentralDirPosValid = true;

  return true;
}

bool ZipFile::loadFileStatSlim(const char* filename, FileStatSlim* fileStat) {
  if (!fileStatSlimCache.empty()) {
    const auto it = fileStatSlimCache.find(filename);
    if (it != fileStatSlimCache.end()) {
      *fileStat = it->second;
      return true;
    }
    return false;
  }

  if (lastLookupValid && lastLookupName == filename) {
    *fileStat = lastLookup;
    return true;
  }

  const ScopedOpenClose zip{*this};
  if (!zip) return false;

  if (!loadZipDetails()) return false;

  // Phase 1: Try scanning from cursor position first
  const uint32_t startPos = lastCentralDirPosValid ? lastCentralDirPos : zipDetails.centralDirOffset;
  uint32_t entryStart = startPos;
  bool wrapped = false;
  CentralDirCursor cursor(file);
  if (!cursor.seek(entryStart)) return false;

  const size_t targetLen = strlen(filename);
  uint8_t header[CENTRAL_HEADER_BYTES];
  char itemName[256];

  while (true) {
    // stop if we've wrapped and reached our start position
    if (wrapped && entryStart >= startPos) break;

    if (cursor.read(header, sizeof(header)) != static_cast<int>(sizeof(header)) ||
        readLe32(header) != CENTRAL_HEADER_SIGNATURE) {
      // End of central directory
      if (!wrapped && startPos != zipDetails.centralDirOffset) {
        // Wrap around to beginning
        entryStart = zipDetails.centralDirOffset;
        if (!cursor.seek(entryStart)) return false;
        wrapped = true;
        continue;
      }
      break;
    }

    const uint16_t nameLen = readLe16(header + 28);
    const uint16_t extraLen = readLe16(header + 30);
    const uint16_t commentLen = readLe16(header + 32);
    // skip name, extra field + comment
    const uint32_t step = sizeof(header) + nameLen + extraLen + commentLen;
    if (entryStart > UINT32_MAX - step) return false;
    const uint32_t nextEntry = entryStart + step;

    // Skip names that are too long or cannot match by length
    if (nameLen == targetLen && nameLen < sizeof(itemName)) {
      const int nameRead = cursor.read(itemName, nameLen);
      if (nameRead != static_cast<int>(nameLen)) {
        LOG_ERR("ZIP", "Failed to read entry name for %s: expected %u bytes, got %d", filename,
                static_cast<unsigned int>(nameLen), nameRead);
        break;
      }
      if (memcmp(itemName, filename, nameLen) == 0) {
        // Found it! Update cursor to next entry
        fileStat->method = readLe16(header + 10);
        fileStat->compressedSize = readLe32(header + 20);
        fileStat->uncompressedSize = readLe32(header + 24);
        fileStat->localHeaderOffset = readLe32(header + 42);
        lastCentralDirPos = nextEntry;
        lastCentralDirPosValid = true;
        lastLookupName.assign(filename, nameLen);
        lastLookup = *fileStat;
        lastLookupValid = true;
        return true;
      }
    }

    entryStart = nextEntry;
    if (!cursor.seek(entryStart)) return false;
  }

  return false;
}

long ZipFile::getDataOffset(const FileStatSlim& fileStat) {
  const ScopedOpenClose zip{*this};
  if (!zip) return -1;

  constexpr auto localHeaderSize = 30;

  uint8_t pLocalHeader[localHeaderSize];
  const uint64_t fileOffset = fileStat.localHeaderOffset;

  if (!file.seek(fileOffset)) return -1;
  const size_t read = file.read(pLocalHeader, localHeaderSize);

  if (read != localHeaderSize) {
    LOG_ERR("ZIP", "Something went wrong reading the local header");
    return -1;
  }

  if (pLocalHeader[0] + (pLocalHeader[1] << 8) + (pLocalHeader[2] << 16) + (pLocalHeader[3] << 24) !=
      0x04034b50 /* ZIP local file header signature */) {
    LOG_ERR("ZIP", "Not a valid zip file header");
    return -1;
  }

  const uint16_t filenameLength = pLocalHeader[26] + (pLocalHeader[27] << 8);
  const uint16_t extraOffset = pLocalHeader[28] + (pLocalHeader[29] << 8);
  const uint64_t dataStart = fileOffset + localHeaderSize + filenameLength + extraOffset;
  if (dataStart > LONG_MAX || dataStart + fileStat.compressedSize > file.size() ||
      (fileStat.method == ZIP_METHOD_STORED && fileStat.compressedSize != fileStat.uncompressedSize))
    return -1;
  return static_cast<long>(dataStart);
}

bool ZipFile::loadZipDetails() {
  if (zipDetails.isSet) {
    return true;
  }

  const ScopedOpenClose zip{*this};
  if (!zip) return false;

  const size_t fileSize = file.size();
  if (fileSize < 22) {
    LOG_ERR("ZIP", "File too small to be a valid zip");
    return false;  // Minimum EOCD size is 22 bytes
  }

  // We scan the last 1KB (or the whole file if smaller) for the EOCD signature
  // 0x06054b50 is stored as 0x50, 0x4b, 0x05, 0x06 in little-endian
  const int scanRange = fileSize > 1024 ? 1024 : fileSize;
  const auto buffer = static_cast<uint8_t*>(malloc(scanRange));
  if (!buffer) {
    LOG_ERR("ZIP", "Failed to allocate memory for EOCD scan buffer");
    return false;
  }

  if (!file.seek(fileSize - scanRange) || file.read(buffer, scanRange) != scanRange) {
    free(buffer);
    return false;
  }

  // Scan backwards for the signature
  int foundOffset = -1;
  for (int i = scanRange - 22; i >= 0; i--) {
    constexpr uint32_t signature = 0x06054b50;
    if (readLe32(buffer + i) == signature && readLe16(buffer + i + 20) <= scanRange - i - 22) {
      foundOffset = i;
      break;
    }
  }

  if (foundOffset == -1) {
    LOG_ERR("ZIP", "EOCD signature not found in zip file");
    free(buffer);
    return false;
  }

  // Now extract the values we need from the EOCD record
  // Relative positions within EOCD:
  // Offset 10: Total number of entries (2 bytes)
  // Offset 16: Offset of start of central directory with respect to the starting disk number (4 bytes)
  zipDetails.totalEntries = readLe16(buffer + foundOffset + 10);
  zipDetails.centralDirOffset = readLe32(buffer + foundOffset + 16);
  const uint32_t directoryBytes = readLe32(buffer + foundOffset + 12);
  free(buffer);
  const auto end = fileSize - scanRange + foundOffset;
  zipDetails.isSet = zipDetails.centralDirOffset <= end && directoryBytes <= end - zipDetails.centralDirOffset &&
                     zipDetails.totalEntries <= directoryBytes / CENTRAL_HEADER_BYTES;
  return zipDetails.isSet;
}

bool ZipFile::open() {
  if (!Storage.openFileForRead("ZIP", filePath, file)) {
    return false;
  }
  return true;
}

bool ZipFile::close() {
  if (file) {
    // Explicit close() required: member variable persists beyond function scope
    file.close();
  }
  lastCentralDirPos = 0;
  lastCentralDirPosValid = false;
  // The archive may change before the next open.
  zipDetails.isSet = false;
  lastLookupValid = false;
  return true;
}

bool ZipFile::getInflatedFileSize(const char* filename, size_t* size) {
  FileStatSlim fileStat = {};
  if (!loadFileStatSlim(filename, &fileStat)) {
    return false;
  }

  *size = static_cast<size_t>(fileStat.uncompressedSize);
  return true;
}

int ZipFile::fillUncompressedSizes(std::deque<SizeTarget>& targets, std::deque<uint32_t>& sizes) {
  if (targets.empty()) {
    return 0;
  }

  const ScopedOpenClose zip{*this};
  if (!zip) return 0;

  if (!loadZipDetails()) return 0;

  CentralDirCursor cursor(file);
  if (!cursor.seek(zipDetails.centralDirOffset)) return 0;
  int matched = 0;
  const int targetCount = static_cast<int>(targets.size());
  uint8_t header[CENTRAL_HEADER_BYTES];
  char itemName[256];
  for (uint16_t entry = 0; entry < zipDetails.totalEntries; ++entry) {
    if (cursor.read(header, sizeof(header)) != sizeof(header) || readLe32(header) != CENTRAL_HEADER_SIGNATURE) break;
    const auto uncompressedSize = readLe32(header + 24);
    const auto nameLen = readLe16(header + 28);
    const auto skip = readLe16(header + 30) + readLe16(header + 32);
    if (nameLen < sizeof(itemName)) {
      if (cursor.read(itemName, nameLen) != nameLen) break;
      uint64_t hash = fnvHash64(itemName, nameLen);
      SizeTarget key = {hash, nameLen, 0};

      auto it = std::lower_bound(targets.begin(), targets.end(), key, [](const SizeTarget& a, const SizeTarget& b) {
        return a.hash < b.hash || (a.hash == b.hash && a.len < b.len);
      });

      while (it != targets.end() && it->hash == hash && it->len == nameLen) {
        if (it->index < sizes.size()) {
          sizes[it->index] = uncompressedSize;
          matched++;
        }
        ++it;
      }

      if (matched >= targetCount) {
        break;
      }
    } else {
      if (!cursor.seekCur(nameLen)) break;
    }
    if (skip && !cursor.seekCur(skip)) break;
  }

  return matched;
}

uint8_t* ZipFile::readFileToMemory(const char* filename, size_t* size, const bool trailingNullByte) {
  const ScopedOpenClose zip{*this};
  if (!zip) return nullptr;

  FileStatSlim fileStat = {};
  if (!loadFileStatSlim(filename, &fileStat)) return nullptr;

  const long fileOffset = getDataOffset(fileStat);
  if (fileOffset < 0) return nullptr;

  if (!file.seek(fileOffset)) return nullptr;

  const auto deflatedDataSize = fileStat.compressedSize;
  const auto inflatedDataSize = fileStat.uncompressedSize;
  if (trailingNullByte && inflatedDataSize == UINT32_MAX) return nullptr;
  const size_t dataSize = static_cast<size_t>(inflatedDataSize) + (trailingNullByte ? 1u : 0u);
  const auto data = static_cast<uint8_t*>(malloc(dataSize));
  if (data == nullptr) {
    LOG_ERR("ZIP", "Failed to allocate memory for output buffer (%zu bytes)", dataSize);
    return nullptr;
  }

  if (fileStat.method == ZIP_METHOD_STORED) {
    // no deflation, just read content
    const size_t dataRead = file.read(data, inflatedDataSize);

    if (dataRead != inflatedDataSize) {
      LOG_ERR("ZIP", "Failed to read data");
      free(data);
      return nullptr;
    }

    // Continue out of block with data set
  } else if (fileStat.method == ZIP_METHOD_DEFLATED) {
    auto* fileReadBuffer = static_cast<uint8_t*>(malloc(1024));
    if (!fileReadBuffer) {
      LOG_ERR("ZIP", "Failed to allocate memory for zip file read buffer");
      free(data);
      return nullptr;
    }

    ZipInflateCtx ctx;
    ctx.file = &file;
    ctx.fileRemaining = deflatedDataSize;
    ctx.readBuf = fileReadBuffer;
    ctx.readBufSize = 1024;

    // One-shot mode: `data` holds the entire output, so back-references
    // resolve inside it and no 32KB window is allocated.
    InflateStream inflate;
    if (!inflate.init(false)) {
      LOG_ERR("ZIP", "Failed to init inflate stream for %s", filename);
      free(fileReadBuffer);
      free(data);
      return nullptr;
    }
    inflate.setFill(zipFillCallback, &ctx);

    if (!inflate.read(data, inflatedDataSize)) {
      LOG_ERR("ZIP", "Failed to inflate file");
      free(fileReadBuffer);
      free(data);
      return nullptr;
    }
    free(fileReadBuffer);

    // Continue out of block with data set
  } else {
    LOG_ERR("ZIP", "Unsupported compression method");
    free(data);
    return nullptr;
  }

  if (trailingNullByte) data[inflatedDataSize] = '\0';
  if (size) *size = inflatedDataSize;
  return data;
}

bool ZipFile::readFileToStream(const char* filename, Print& out, const size_t chunkSize, const bool allowEarlyStop) {
  const ScopedOpenClose zip{*this};
  if (!zip) return false;

  FileStatSlim fileStat = {};
  if (!loadFileStatSlim(filename, &fileStat)) return false;

  const long fileOffset = getDataOffset(fileStat);
  if (fileOffset < 0) return false;

  if (!chunkSize || !file.seek(fileOffset)) return false;
  const auto deflatedDataSize = fileStat.compressedSize;
  const auto inflatedDataSize = fileStat.uncompressedSize;

  if (fileStat.method == ZIP_METHOD_STORED) {
    // no deflation, just read content
    const auto buffer = static_cast<uint8_t*>(malloc(chunkSize));
    if (!buffer) {
      LOG_ERR("ZIP", "Failed to allocate memory for buffer");
      return false;
    }

    size_t remaining = inflatedDataSize;
    while (remaining > 0) {
      const int dataRead = file.read(buffer, std::min(remaining, chunkSize));
      if (dataRead <= 0) {
        LOG_ERR("ZIP", "Could not read more bytes");
        free(buffer);
        return false;
      }

      if (out.write(buffer, dataRead) != static_cast<size_t>(dataRead)) {
        free(buffer);
        if (allowEarlyStop) return true;  // sink has what it needs
        LOG_ERR("ZIP", "Failed to write all output bytes to stream");
        return false;
      }
      remaining -= dataRead;
    }

    free(buffer);
    return true;
  }

  if (fileStat.method == ZIP_METHOD_DEFLATED) {
    auto* fileReadBuffer = static_cast<uint8_t*>(malloc(chunkSize));
    if (!fileReadBuffer) {
      LOG_ERR("ZIP", "Failed to allocate memory for zip file read buffer");
      return false;
    }

    auto* outputBuffer = static_cast<uint8_t*>(malloc(chunkSize));
    if (!outputBuffer) {
      LOG_ERR("ZIP", "Failed to allocate memory for output buffer");
      free(fileReadBuffer);
      return false;
    }

    ZipInflateCtx ctx;
    ctx.file = &file;
    ctx.fileRemaining = deflatedDataSize;
    ctx.readBuf = fileReadBuffer;
    ctx.readBufSize = chunkSize;

    InflateStream inflate;
    if (!inflate.init(true)) {
      LOG_ERR("ZIP", "Failed to init inflate stream for %s", filename);
      free(outputBuffer);
      free(fileReadBuffer);
      return false;
    }
    inflate.setFill(zipFillCallback, &ctx);

    bool success = false;
    size_t totalProduced = 0;
    uint8_t noProgressLoops = 0;

    while (true) {
      size_t produced;
      const InflateStream::Status status = inflate.readAtMost(outputBuffer, chunkSize, &produced);

      totalProduced += produced;
      if (totalProduced > static_cast<size_t>(inflatedDataSize)) {
        LOG_ERR("ZIP", "Decompressed size exceeds expected (%zu > %zu)", totalProduced,
                static_cast<size_t>(inflatedDataSize));
        break;
      }

      if (produced > 0) {
        if (out.write(outputBuffer, produced) != produced) {
          if (allowEarlyStop) {
            success = true;  // sink has what it needs
          } else {
            LOG_ERR("ZIP", "Failed to write all output bytes to stream");
          }
          break;
        }
      }

      if (status == InflateStream::Status::Done) {
        if (totalProduced != static_cast<size_t>(inflatedDataSize)) {
          LOG_ERR("ZIP", "Decompressed size mismatch (expected %zu, got %zu)", static_cast<size_t>(inflatedDataSize),
                  totalProduced);
          break;
        }
        LOG_DBG("ZIP", "Decompressed %d bytes into %d bytes", deflatedDataSize, inflatedDataSize);
        success = true;
        break;
      }

      if (status == InflateStream::Status::Error) {
        LOG_ERR("ZIP", "Decompression failed");
        break;
      }
      // InflateStream::Status::Ok: output buffer full, continue
    }

    free(outputBuffer);
    free(fileReadBuffer);
    return success;  // inflate destructor frees the decompressor state + window
  }

  LOG_ERR("ZIP", "Unsupported compression method");
  return false;
}
