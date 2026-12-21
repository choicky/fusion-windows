#pragma once

#include "latency.hpp"
#include <cstdio>
#include <cstring>
#include <string>
#include <windows.h>

namespace fusion::win32 {
// Serialized by the owning diagnostic sink. Fail closed on an existing path
// (including PID reuse), short write or overflow. Never mix process lifetimes.
class SummaryFile {
public:
  bool open(const std::wstring &path) {
    file_ = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, CREATE_NEW,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
    return file_ != INVALID_HANDLE_VALUE;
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
