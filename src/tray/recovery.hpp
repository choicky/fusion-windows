#pragma once
#include "fusion/host_health.hpp"
#include "tray/tray_state.hpp"

#include <windows.h>
#include <cstdio>
#include <string>

namespace fusion::tray {
inline bool unhealthy(const std::wstring &scope, DWORD pid) {
  if (scope.empty() || !pid)
    return false;
  HANDLE event = OpenEventW(SYNCHRONIZE, FALSE, unhealthy_event_name(scope, pid).c_str());
  if (!event)
    return false;
  const bool signalled = WaitForSingleObject(event, 0) == WAIT_OBJECT_0;
  CloseHandle(event);
  return signalled;
}

// Both writers use UTF-8 and rotate to the same sibling. No text from a
// process, window or input event is accepted here.
inline void recovery_log(const std::wstring &base, const char *event) {
  if (base.empty())
    return;
  const auto dir = base + L"\\fusion-tray";
  CreateDirectoryW(dir.c_str(), nullptr);
  const auto path = dir + L"\\recovery.log";
  SYSTEMTIME t{};
  GetSystemTime(&t);
  char line[256];
  const int count = std::snprintf(line, sizeof(line), "%04u-%02u-%02uT%02u:%02u:%02uZ %s\r\n",
      t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, event);
  if (count <= 0 || static_cast<size_t>(count) >= sizeof(line))
    return;
  WIN32_FILE_ATTRIBUTE_DATA data{};
  if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) &&
      (data.nFileSizeHigh || data.nFileSizeLow + count > 256u * 1024u))
    MoveFileExW(path.c_str(), (path + L".1").c_str(), MOVEFILE_REPLACE_EXISTING);
  HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file != INVALID_HANDLE_VALUE) {
    DWORD written = 0;
    WriteFile(file, line, static_cast<DWORD>(count), &written, nullptr);
    CloseHandle(file);
  }
}

class RestartProcess {
 public:
  ~RestartProcess() {
    if (process_)
      CloseHandle(process_);
  }

  bool busy() {
    if (!process_)
      return false;
    if (WaitForSingleObject(process_, 0) != WAIT_OBJECT_0)
      return true;
    DWORD status = 0;
    GetExitCodeProcess(process_, &status);
    CloseHandle(process_);
    process_ = nullptr;
    last_status_ = status;
    return false;
  }

  DWORD status() const { return last_status_; }

  // Manual launches retain their console and pause. The automatic child has
  // no console, cannot activate a window and is reaped only on a later poll.
  bool launch(const std::wstring &directory, Action action, DWORD pid) {
    if (directory.empty() || busy())
      return false;
    wchar_t system[MAX_PATH];
    const UINT n = GetSystemDirectoryW(system, MAX_PATH);
    if (!n || n >= MAX_PATH)
      return false;
    const auto exe = std::wstring(system) + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
    const bool manual = action == Action::None;
    auto cmd = L"\"" + exe + L"\" -NoProfile -ExecutionPolicy Bypass -File \"" +
               directory + L"\\restart-host.ps1\"";
    if (manual)
      cmd += L" -Pause";
    else {
      cmd += L" -Automatic -Reason ";
      cmd += action == Action::Unhealthy ? L"Unhealthy" : L"Exited";
      cmd += L" -ObservedPid " + std::to_wstring(pid);
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = manual ? SW_SHOWNORMAL : SW_HIDE;
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                        manual ? CREATE_NEW_CONSOLE : CREATE_NO_WINDOW, nullptr,
                        directory.c_str(), &si, &child))
      return false;
    CloseHandle(child.hThread);
    // The manual process may sit at -Pause indefinitely after releasing
    // the restart marker and mutex. Only track automatic runs here.
    if (manual)
      CloseHandle(child.hProcess);
    else
      process_ = child.hProcess;
    return true;
  }

 private:
  HANDLE process_ = nullptr;
  DWORD last_status_ = 0;
};
} // namespace fusion::tray
