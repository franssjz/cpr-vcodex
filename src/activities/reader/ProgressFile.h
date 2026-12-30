#pragma once

#include <HalStorage.h>
#include <Logging.h>
#include <OwnedFileSwap.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace ProgressFile {

// A missing file is a new book. A present but unreadable file must never
// turn into a first-page save or a migration from an older cache.
inline int readRecord(const char* module, const std::string& stable, const std::string& legacy, uint8_t* data,
                      size_t capacity, bool& fromLegacy) {
  fromLegacy = false;
  const std::string* path = &stable;
  if (!stable.empty() && !OwnedFileSwap::recover(stable)) return -1;
  if (stable.empty() || !Storage.exists(stable.c_str())) {
    if (!OwnedFileSwap::recover(legacy)) return -1;
    if (!Storage.exists(legacy.c_str())) return 0;
    path = &legacy;
  }
  HalFile file;
  if (!Storage.openFileForRead(module, *path, file)) return -1;
  const auto size = file.fileSize64();
  const bool valid = size <= capacity && (size == 4 || size == 6 || size == 10);
  const int count = valid ? file.read(data, size) : -1;
  if (!file.close() || count < 0 || static_cast<uint64_t>(count) != size) return -1;
  fromLegacy = path == &legacy && !stable.empty();
  return count;
}

inline bool writeAtomicPath(const char* moduleName, const std::string& finalPath, const uint8_t* data, size_t len) {
  const std::string tmpPath = finalPath + ".tmp";

  {
    HalFile file;
    if (!Storage.openFileForWrite(moduleName, tmpPath, file)) {
      LOG_ERR(moduleName, "Could not open temp progress file for write: %s", tmpPath.c_str());
      return false;
    }

    const size_t written = file.write(data, len);
    if (written != len) {
      LOG_ERR(moduleName, "Short write saving progress to %s: %u/%u bytes", tmpPath.c_str(), (unsigned)written,
              (unsigned)len);
      file.close();
      Storage.remove(tmpPath.c_str());
      return false;
    }

    if (!file.close()) {
      Storage.remove(tmpPath.c_str());
      return false;
    }
  }
  if (OwnedFileSwap::promote(moduleName, tmpPath, finalPath, len)) return true;
  LOG_ERR(moduleName, "Failed to commit progress: %s", finalPath.c_str());
  Storage.remove(tmpPath.c_str());
  return false;
}

// Writes reader progress to `<cachePath>/progress.bin` (see writeAtomicPath).
inline bool writeAtomic(const char* moduleName, const std::string& cachePath, const uint8_t* data, size_t len) {
  return writeAtomicPath(moduleName, cachePath + "/progress.bin", data, len);
}

// Upstream-compatible form (module tag "PRG").
inline bool writeAtomic(const std::string& cachePath, const uint8_t* data, size_t len) {
  return writeAtomic("PRG", cachePath, data, len);
}

}  // namespace ProgressFile
