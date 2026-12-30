#pragma once

#include <HalStorage.h>
#include <Logging.h>

#include <string>

// Only for firmware-owned paths. .prev is a short-lived rollback file, never
// the user's .bak. FAT rename cannot overwrite an existing destination.
namespace OwnedFileSwap {
inline bool recover(const std::string& path) {
  if (path.empty() || Storage.exists(path.c_str())) return true;
  const auto previous = path + ".prev";
  return !Storage.exists(previous.c_str()) || Storage.rename(previous.c_str(), path.c_str());
}

// Both files must be closed. Leave the old contents recoverable even if a
// second SD error prevents rollback. Never copy into a live destination.
inline bool promote(const char* module, const std::string& temp, const std::string& path, size_t expected) {
  HalFile check;
  if (!expected || !Storage.openFileForRead(module, temp, check)) return false;
  const bool complete = check.fileSize64() == expected;
  if (!check.close() || !complete || !recover(path)) return false;

  const auto previous = path + ".prev";
  const bool hadFile = Storage.exists(path.c_str());
  if (hadFile) {
    if (Storage.exists(previous.c_str()) && !Storage.remove(previous.c_str())) return false;
    if (!Storage.rename(path.c_str(), previous.c_str())) return false;
  }
  if (!Storage.rename(temp.c_str(), path.c_str())) {
    if (hadFile && !Storage.rename(previous.c_str(), path.c_str())) {
      LOG_ERR(module, "Rollback pending: %s", path.c_str());
    }
    return false;
  }
  if (hadFile) Storage.remove(previous.c_str());
  return true;
}
}  // namespace OwnedFileSwap
