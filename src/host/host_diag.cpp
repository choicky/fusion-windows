#include "host/host_diag.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "win32/summary_file.hpp"
#include <atomic>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <mutex>
#include <vector>

namespace fusion::host::diag {

namespace {

constexpr wchar_t kDirectoryName[] = L"fusion-host";
constexpr wchar_t kFilePattern[] = L"fusion-host-*.log";
constexpr wchar_t kOptInVariable[] = L"FUSION_HOST_DIAGNOSTICS";

constexpr wchar_t summary_prefix[] = L"fusion-summary-host-";
constexpr int summary_retention = 20;
constexpr unsigned slow_us = 50000;

struct LogState {
  win32::SummaryFile summary;
  measurement::LatencyHistogram latency;
  std::uint64_t seq = 1, start = 0;
  std::mutex mutex;
  HANDLE file = INVALID_HANDLE_VALUE;
  std::size_t written = 0;
  bool enabled = false;
  std::atomic<bool> initialized{false};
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

// %LOCALAPPDATA%\fusion-host (empty when LOCALAPPDATA is unavailable).
std::wstring directory_path() {
  wchar_t base[MAX_PATH];
  const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    return {};
  }
  return std::wstring(base) + L'\\' + kDirectoryName;
}

std::wstring file_path() {
  const std::wstring directory = directory_path();
  if (directory.empty()) {
    return {};
  }
  return directory + L"\\fusion-host-" + std::to_wstring(GetCurrentProcessId()) + L".log";
}

void create_directory(const std::wstring &directory) {
  if (directory.empty()) {
    return;
  }
  // Create every component; an existing one is fine.
  for (std::size_t i = 0; i < directory.size(); ++i) {
    if (directory[i] != L'\\' || i == 0) {
      continue;
    }
    CreateDirectoryW(directory.substr(0, i).c_str(), nullptr);
  }
  CreateDirectoryW(directory.c_str(), nullptr);
}

// Reserve one slot for this process in the specified stream. Directories are
// skipped, and a failed delete is ignored (another Host may hold the file).
void apply_retention(const std::wstring &glob, int count, const std::wstring &exclude = {}) {
  const std::wstring directory = directory_path();
  if (directory.empty()) {
    return;
  }
  const std::wstring pattern = directory + L'\\' + glob;
  WIN32_FIND_DATAW data{};
  HANDLE find = FindFirstFileW(pattern.c_str(), &data);
  if (find == INVALID_HANDLE_VALUE) {
    return;
  }
  struct Entry {
    std::wstring name;
    unsigned long long last_write;
  };
  std::vector<Entry> entries;
  do {
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 || exclude == data.cFileName) {
      continue;
    }
    ULARGE_INTEGER stamp{};
    stamp.LowPart = data.ftLastWriteTime.dwLowDateTime;
    stamp.HighPart = data.ftLastWriteTime.dwHighDateTime;
    entries.push_back(Entry{data.cFileName, stamp.QuadPart});
  } while (FindNextFileW(find, &data) != 0);
  FindClose(find);

  std::sort(entries.begin(), entries.end(), [](const Entry &left, const Entry &right) {
    if (left.last_write != right.last_write) {
      return left.last_write > right.last_write;
    }
    return left.name > right.name; // deterministic when two files share a stamp
  });
  const std::size_t keep = count > 1 ? static_cast<std::size_t>(count - 1) : 0;
  for (std::size_t i = keep; i < entries.size(); ++i) {
    DeleteFileW((directory + L'\\' + entries[i].name).c_str());
  }
}

// Bounded growth: once the file has reached kMaxFileBytes it is recreated empty.
void open_locked(LogState &state) {
  close_locked(state);
  const std::wstring path = file_path();
  if (path.empty()) {
    return;
  }
  create_directory(directory_path());
  state.file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

void initialize_locked(LogState &state) {
  if (state.initialized) {
    return;
  }
  wchar_t value[16] = {};
  const DWORD length =
      GetEnvironmentVariableW(kOptInVariable, value, static_cast<DWORD>(std::size(value)));
  state.enabled =
      length > 0 && length < std::size(value) &&
      (_wcsicmp(value, L"1") == 0 || _wcsicmp(value, L"true") == 0 || _wcsicmp(value, L"on") == 0);
  if (state.enabled) {
    apply_retention(kFilePattern, kRetentionFiles);
    open_locked(state);
    const auto directory = directory_path();
    if (!directory.empty()) {
      auto path = directory + L'\\' + summary_prefix + std::to_wstring(GetCurrentProcessId()) + L".log";
      if (state.summary.open(path))
        apply_retention(std::wstring(summary_prefix) + L"*.log", summary_retention,
                        path.substr(directory.size() + 1));
    }
  }
  state.initialized = true;
}

} // namespace

void initialize() {
  LogState &state = log_state();
  std::lock_guard<std::mutex> guard(state.mutex);
  initialize_locked(state);
}

bool enabled() {
  auto &state = log_state();
  if (!state.initialized.load(std::memory_order_acquire))
    initialize();
  return state.enabled;
}

namespace {
const char *safe(const char *details) {
  if (!details)
    return "";
  for (const char *marker : {"vk=", "symbolic=", "text=", "preedit=", "commit=", "candidate="})
    if (std::strstr(details, marker))
      return "privacy=redacted";
  return details;
}

void emit_locked(LogState &state) {
  if (!state.latency.n)
    return;
  const auto fields = state.latency.line("host_invoke", state.seq, state.start, GetTickCount64());
  state.summary.append("HOST_LATENCY", safe(fields.c_str()));
  ++state.seq;
  state.latency = {};
}
} // namespace

void summary(const char *name, const char *details) {
  if (!enabled() || std::strcmp(name, "PROCESS") == 0)
    return;
  auto &state = log_state();
  std::lock_guard guard(state.mutex);
  state.summary.append(name, safe(details));
}

void sample_send(std::uint64_t start_ms, std::uint64_t elapsed_us) noexcept try {
  auto &state = log_state();
  std::lock_guard guard(state.mutex);
  if (!state.latency.n || start_ms < state.start)
    state.start = start_ms;
  state.latency.add(elapsed_us);
  if (elapsed_us >= slow_us) {
    const auto fields = "kind=send elapsed_ms=" + std::to_string(elapsed_us / 1000);
    state.summary.append("HOST_INVOKE_SLOW", safe(fields.c_str()));
  }
  if (state.latency.n >= measurement::window_size)
    emit_locked(state);
} catch (...) {
  // Allocation failure must not interrupt the response.
}

void flush_latency() noexcept try {
  auto &state = log_state();
  std::lock_guard guard(state.mutex);
  emit_locked(state);
} catch (...) {
  // Shutdown is independent of diagnostics.
}

void event(const char *name, const char *details) {
  if (!enabled())
    return;
  LogState &state = log_state();
  std::lock_guard<std::mutex> guard(state.mutex);
  if (state.file == INVALID_HANDLE_VALUE || state.written >= kMaxFileBytes) {
    open_locked(state);
  }
  if (state.file == INVALID_HANDLE_VALUE) {
    return;
  }
  // U3: technical fields only. A caller that accidentally passes a key/text
  // bearing field is reduced to a technical marker instead of writing it.
  const char *safe_details = safe(details);
  char line[1024];
  const int length = std::snprintf(line, sizeof(line), "ts=%llu pid=%lu tid=%lu %s %s\r\n",
                                   static_cast<unsigned long long>(GetTickCount64()),
                                   GetCurrentProcessId(), GetCurrentThreadId(), name, safe_details);
  if (length <= 0 || static_cast<std::size_t>(length) >= sizeof(line)) {
    return;
  }
  DWORD appended = 0;
  WriteFile(state.file, line, static_cast<DWORD>(length), &appended, nullptr);
  state.written += appended;
}

std::string utf8(const std::wstring &text) {
  if (text.empty()) {
    return {};
  }
  const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                       nullptr, 0, nullptr, nullptr);
  if (size <= 0) {
    return "(unavailable)";
  }
  std::string result(static_cast<std::size_t>(size), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), result.data(), size,
                      nullptr, nullptr);
  return result;
}

void reset_for_tests() {
  LogState &state = log_state();
  std::lock_guard<std::mutex> guard(state.mutex);
  close_locked(state);
  state.summary.close();
  state.latency = {};
  state.seq = 1;
  state.enabled = false;
  state.initialized = false;
}

} // namespace fusion::host::diag
