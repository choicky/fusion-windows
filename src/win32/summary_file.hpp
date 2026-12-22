#pragma once

#include "latency.hpp"
#include <cstdio>
#include <cstring>
#include <string>
#include <windows.h>

namespace fusion::win32 {
// Serialized by the owning sink. CREATE_NEW arbitrates collisions even across
// processes. A short write or overflow permanently stops this stream.
class SummaryFile {
public:
  // Input ends in .log. Return the actual path to the retention owner.
  // Retry only name collisions, never permission or other I/O errors.
  bool open(std::wstring &path) noexcept try {
    const auto extension = path.size() - 4;
    const auto original = path;
    for (std::uint64_t suffix = 2;; ++suffix) {
      file_ = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, CREATE_NEW,
                          FILE_ATTRIBUTE_NORMAL, nullptr);
      if (file_ != INVALID_HANDLE_VALUE)
        return true;
      const auto error = GetLastError();
      if (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS)
        return false;
      path = original;
      path.insert(extension, L"-" + std::to_wstring(suffix));
    }
  } catch (...) {
    return false;
  }

  void append(const char *name, const char *safe) noexcept {
    if (file_ == INVALID_HANDLE_VALUE || full_)
      return;
    char line[1024];
    const int n =
        std::snprintf(line, sizeof(line), "ts=%llu pid=%lu tid=%lu %s %s\r\n", GetTickCount64(),
                      GetCurrentProcessId(), GetCurrentThreadId(), name, safe);
    if (n <= 0 || static_cast<std::size_t>(n) >= sizeof(line))
      return;
    DWORD written{};
    if (used_ + n > measurement::file_limit ||
        !WriteFile(file_, line, static_cast<DWORD>(n), &written, nullptr) ||
        written != static_cast<DWORD>(n)) {
      full_ = true;
      return;
    }
    used_ += written;
  }

  void close() noexcept {
    if (file_ != INVALID_HANDLE_VALUE)
      CloseHandle(file_);
    file_ = INVALID_HANDLE_VALUE;
    used_ = 0;
    full_ = false;
  }

private:
  HANDLE file_ = INVALID_HANDLE_VALUE;
  std::size_t used_{};
  bool full_{};
};
} // namespace fusion::win32
