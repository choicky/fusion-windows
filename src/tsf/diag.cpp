#include "tsf/diag.hpp"

#include "win32/srw_mutex.hpp"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <mutex> // std::lock_guard only; the guarded object is win32::SrwMutex

namespace fusion::tsf::diag {

namespace {

// This DLL is loaded into third-party processes, so it must not hold CRT-owned
// synchronization state; see win32/srw_mutex.hpp for the measured failure. Do not
// reintroduce std::mutex, std::condition_variable or iostreams here.
struct LogState {
  win32::SrwMutex mutex;
  HANDLE file = INVALID_HANDLE_VALUE;
  std::size_t written = 0;
  bool enabled = false;
  bool initialized = false;
};

LogState &log_state() {
  static LogState state;
  return state;
}

void close_locked(LogState &state) {
  if (state.file != INVALID_HANDLE_VALUE) {
    CloseHandle(state.file);
    state.file = INVALID_HANDLE_VALUE;
  }
  state.written = 0;
}

// Bounded growth: once the file exceeds kMaxFileBytes it is recreated empty.
void ensure_open_locked(LogState &state) {
  if (!state.initialized) {
    state.initialized = true;
    wchar_t opt_in[16] = {};
    const DWORD length = GetEnvironmentVariableW(L"FUSION_TSF_DIAGNOSTICS", opt_in,
                                                  static_cast<DWORD>(std::size(opt_in)));
    state.enabled = length > 0 && length < std::size(opt_in) &&
                    (_wcsicmp(opt_in, L"1") == 0 || _wcsicmp(opt_in, L"true") == 0 ||
                     _wcsicmp(opt_in, L"on") == 0);
  }
  if (!state.enabled) {
    return;
  }
  if (state.file != INVALID_HANDLE_VALUE && state.written < kMaxFileBytes) {
    return;
  }
  close_locked(state);
  wchar_t path[MAX_PATH * 2];
  int length = 0;
  wchar_t requested[MAX_PATH * 2];
  DWORD requested_length = GetEnvironmentVariableW(L"FUSION_TSF_LOG", requested,
                                                   static_cast<DWORD>(std::size(requested)));
  if (requested_length > 0 && requested_length < std::size(requested)) {
    length =
        swprintf(path, std::size(path), L"%.*ls", static_cast<int>(requested_length), requested);
  } else {
    wchar_t base[MAX_PATH];
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH) == 0) {
      return;
    }
    length = swprintf(path, std::size(path), L"%ls\\fusion-tsf\\fusion-tsf-%lu.log", base,
                      GetCurrentProcessId());
  }
  if (length <= 0 || static_cast<std::size_t>(length) >= std::size(path)) {
    return;
  }
  for (wchar_t *p = path; *p; ++p) {
    if (*p == L'\\') {
      const wchar_t saved = p[1];
      p[1] = L'\0';
      CreateDirectoryW(path, nullptr);
      p[1] = saved;
    }
  }
  state.file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

} // namespace

void event(const char *name, const char *details) {
  LogState &state = log_state();
  std::lock_guard<win32::SrwMutex> guard(state.mutex);
  ensure_open_locked(state);
  if (state.file == INVALID_HANDLE_VALUE) {
    return;
  }
  // Diagnostics are an explicit developer opt-in and remain content-free even
  // when enabled. Callers that accidentally pass a key/text-bearing field are
  // reduced to a technical privacy marker rather than written verbatim.
  const char *safe_details = details ? details : "";
  for (const char *marker : {"vk=", "symbolic=", "text=", "preedit=", "commit=", "candidate="}) {
    if (std::strstr(safe_details, marker) != nullptr) {
      safe_details = "privacy=redacted";
      break;
    }
  }
  char line[1024];
  int length =
      std::snprintf(line, sizeof(line), "ts=%llu pid=%lu tid=%lu %s %s\r\n",
                    static_cast<unsigned long long>(GetTickCount64()), GetCurrentProcessId(),
                    GetCurrentThreadId(), name, safe_details);
  if (length <= 0) {
    return;
  }
  DWORD appended = 0;
  WriteFile(state.file, line, static_cast<DWORD>(length), &appended, nullptr);
  state.written += appended;
}

void info(const char *name, const char *details) { event(name, details); }

void warn(const char *name, const char *details) { event(name, details); }

void detail::diagf(const char *name, const char *fmt, ...) {
  char buffer[512];
  va_list args;
  va_start(args, fmt);
  std::vsnprintf(buffer, sizeof(buffer), fmt, args);
  va_end(args);
  diag::event(name, buffer);
}

} // namespace fusion::tsf::diag
