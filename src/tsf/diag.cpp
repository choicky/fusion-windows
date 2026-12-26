#include "tsf/diag.hpp"
#include "tsf/diag_summary.hpp"
#include "win32/summary_file.hpp"

#include "win32/srw_mutex.hpp"

#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <mutex> // std::lock_guard only; the guarded object is win32::SrwMutex
#include <string_view>

namespace fusion::tsf::diag {

namespace {

// This DLL is loaded into third-party processes, so it must not hold CRT-owned
// synchronization state; see win32/srw_mutex.hpp for the measured failure. Do not
// reintroduce std::mutex, std::condition_variable or iostreams here.
struct LogState {
  win32::SrwMutex mutex;
  win32::SummaryFile summary;
  bool attempted = false;
  HANDLE file = INVALID_HANDLE_VALUE;
  std::size_t written = 0;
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
bool has_content(const char *name, std::string_view details);

void ensure_open_locked(LogState &state, bool detail) {
  if ((!detail && state.attempted) ||
      (detail && state.file != INVALID_HANDLE_VALUE && state.written < kMaxFileBytes)) {
    return;
  }
  if (detail)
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
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (!n || n >= MAX_PATH) {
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
  if (!state.attempted) {
    state.attempted = true;
    try {
      std::wstring target(path);
      const auto pos = target.find_last_of(L"\\/") + 1;
      if (requested_length && requested_length < std::size(requested)) {
        target.insert(pos, L"fusion-summary-");
        if (target.size() < 4 || _wcsicmp(target.c_str() + target.size() - 4, L".log"))
          target += L".log";
      } else {
        target.insert(pos + std::wstring_view(L"fusion-").size(), L"summary-");
      }
      wchar_t image[1024]{};
      const DWORD n = GetModuleFileNameW(nullptr, image, static_cast<DWORD>(std::size(image)));
      const auto fields = image_field + image_name(n < std::size(image) ? image : L"") +
                          (sizeof(void *) == 4 ? " arch=x86" : " arch=x64");
      if (!has_content("PROCESS", fields) && state.summary.open(target))
        state.summary.append("PROCESS", fields.c_str());
    } catch (...) {
      // An unavailable summary must not disable detail or affect input.
    }
  }
  if (!detail)
    return;
  state.file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

// "end_context=" contains the redaction marker "text=". Permit the lifecycle
// counter in the pop line, preserving all other matches including a later text=.
bool has_content(const char *name, std::string_view details) {
  constexpr std::string_view end_context = "end_context=";
  constexpr auto prefix = end_context.size() - std::string_view("text=").size();
  const bool is_pop = std::strcmp(name, "CONTEXT_POP") == 0;
  for (const std::string_view marker : {"vk=", "symbolic=", "text=", "preedit=", "commit=",
                                        "candidate="}) {
    for (auto pos = details.find(marker); pos != std::string_view::npos;
         pos = details.find(marker, pos + marker.size())) {
      const auto value = pos + marker.size();
      if (!(is_pop && marker == "text=" && pos >= prefix &&
            details.substr(pos - prefix, end_context.size()) == end_context &&
            (pos == prefix || details[pos - prefix - 1] == ' ') &&
            value < details.size() && (details[value] == '0' || details[value] == '1') &&
            (value + 1 == details.size() || details[value + 1] == ' ')))
        return true;
    }
  }
  return false;
}

} // namespace

// One atomic load on the warm path. First use can race across UI threads.
bool enabled() noexcept {
  static_assert(std::atomic<int>::is_always_lock_free);
  static constinit std::atomic<int> cached{-1};
  const int value = cached.load(std::memory_order_relaxed);
  if (value >= 0)
    return value != 0;
  static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
  InitOnceExecuteOnce(&once, [](PINIT_ONCE, PVOID, PVOID *) -> BOOL {
    wchar_t opt_in[16]{};
    const DWORD n = GetEnvironmentVariableW(L"FUSION_TSF_DIAGNOSTICS", opt_in,
                                            static_cast<DWORD>(std::size(opt_in)));
    cached.store(n && n < std::size(opt_in) &&
                     (!_wcsicmp(opt_in, L"1") || !_wcsicmp(opt_in, L"true") ||
                      !_wcsicmp(opt_in, L"on")),
                 std::memory_order_relaxed);
    return TRUE;
  }, nullptr, nullptr);
  return cached.load(std::memory_order_relaxed) == 1;
}

namespace {
void write_detail(const char *name, const char *details) {
  LogState &state = log_state();
  std::lock_guard<win32::SrwMutex> guard(state.mutex);
  ensure_open_locked(state, true);
  if (state.file == INVALID_HANDLE_VALUE) {
    return;
  }
  // Diagnostics are an explicit developer opt-in and remain content-free even
  // when enabled. Callers that accidentally pass a key/text-bearing field are
  // reduced to a technical privacy marker rather than written verbatim.
  const char *safe_details = details ? details : "";
  if (has_content(name, safe_details) || std::strstr(safe_details, image_field))
    safe_details = "privacy=redacted";
  char line[1024];
  int length =
      std::snprintf(line, sizeof(line), "ts=%llu pid=%lu tid=%lu %s %s\r\n",
                    static_cast<unsigned long long>(GetTickCount64()), GetCurrentProcessId(),
                    GetCurrentThreadId(), name, safe_details);
  if (length <= 0 || static_cast<std::size_t>(length) >= sizeof(line)) {
    return;
  }
  DWORD appended = 0;
  WriteFile(state.file, line, static_cast<DWORD>(length), &appended, nullptr);
  state.written += appended;
}

} // namespace

void event(const char *name, const char *details) {
  if (enabled())
    write_detail(name, details);
}

void summary(const char *name, const char *details) {
  if (!enabled() || !details || std::strcmp(name, "PROCESS") == 0)
    return;
  auto &state = log_state();
  std::lock_guard guard(state.mutex);
  ensure_open_locked(state, false);
  state.summary.append(name, has_content(name, details) || std::strstr(details, image_field)
                                 ? "privacy=redacted" : details);
}

void info(const char *name, const char *details) { event(name, details); }

void warn(const char *name, const char *details) { event(name, details); }

void diagf(const char *name, const char *fmt, ...) {
  if (!enabled())
    return;
  char buffer[512];
  va_list args;
  va_start(args, fmt);
  std::vsnprintf(buffer, sizeof(buffer), fmt, args);
  va_end(args);
  write_detail(name, buffer);
}

} // namespace fusion::tsf::diag
