#pragma once
#include <filesystem>
#include <cstdlib>
#include <stdexcept>
#include <windows.h>

namespace fusion::learned_snapshot {
namespace fs = std::filesystem;

inline constexpr wchar_t folder[] = L"fusion-settings/backups/learned";
inline constexpr wchar_t dictionary[] = L"user.dict";
inline constexpr wchar_t history[] = L"user.history";
inline constexpr wchar_t english[] = L"mixed_english_user.tsv";

inline bool exists_unlinked(const fs::path &path, bool directory) {
  const auto attributes = GetFileAttributesW(path.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES) {
    const auto error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
      return false;
  } else if (!(attributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
             static_cast<bool>(attributes & FILE_ATTRIBUTE_DIRECTORY) == directory) {
    return true;
  }
  throw std::runtime_error("Invalid backup location.");
}

// Never follow links or recursively remove a tree. An unknown entry prevents
// reuse. Only the three fixed leaves of a previous snapshot may be removed.
inline fs::path prepare() {
  const auto *local = _wgetenv(L"LOCALAPPDATA");
  fs::path target(local ? local : L"");
  if (!target.is_absolute() || !exists_unlinked(target, true))
    throw std::runtime_error("No local backup location.");
  for (const auto &part : fs::path(folder)) {
    target /= part;
    if (!exists_unlinked(target, true))
      fs::create_directory(target);
    if (!exists_unlinked(target, true))
      throw std::runtime_error("Cannot prepare backup.");
  }
  for (auto leaf : {dictionary, history, english}) {
    if (exists_unlinked(target / leaf, false))
      fs::remove(target / leaf);
  }
  if (!fs::is_empty(target))
    throw std::runtime_error("Cannot clean previous backup.");
  return target;
}

inline void copy_files(const fs::path &source, const fs::path &target) {
  try {
    for (auto leaf : {dictionary, history, english}) {
      if (!exists_unlinked(source / leaf, false) && leaf == english)
        continue;
      if (!CopyFileW((source / leaf).c_str(), (target / leaf).c_str(), TRUE))
        throw std::runtime_error("Cannot copy learned data.");
    }
  } catch (...) {
    // The destination was empty. A still-locked file will be checked again
    // by prepare() before any later request can succeed.
    for (auto leaf : {dictionary, history, english})
      DeleteFileW((target / leaf).c_str());
    throw;
  }
}
} // namespace fusion::learned_snapshot
