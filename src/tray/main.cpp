// U7: the minimal per-user tray surface for the packaged product.
//
// Scope (U7 and D092, controller Stage 6 plan §8.7):
//   - one tray icon per interactive user x session, reporting whether *this
//     user's* Host is running in *this* session;
//   - one balloon when the automatic restart cap blocks recovery, no
//     balloon for an intentional manual restart or a session end;
//   - a cancelled session end (WM_ENDSESSION(FALSE)) resumes normal reporting,
//     and a tray that already exited for a session end that was then cancelled is
//     restarted by its own task's cancellation trigger, like the Host;
//   - explicit restart, log folder and exit actions;
//   - left click on the icon opens the settings window, or brings the window that is
//     already open to the foreground instead of stacking a duplicate; the right-click
//     menu keeps every action above and stays keyboard reachable;
//   - poll the Host fence and restart through the existing tool. A running process is
//     not reported as healthy: the status is "running (pid N)" / "not running".
//
// It lives outside the Host and outside the application-local TSF DLL on
// purpose: a crashed Host cannot report itself, and one tray per application
// would be a second status authority. It delegates restart to the script. Exiting
// the tray leaves the Host running and suspends automatic recovery. Only
// technical recovery.log events are always enabled.
//
// Usage:
//   FusionTray.exe            tray icon, message loop
//   FusionTray.exe --status   one-shot read-only probe, no window, no icon:
//                             exit 0 host=running, 1 host=absent, 2 unverified

#include "fusion/tray_settings_request.hpp"
#include "tray/application_menu.hpp"
#include "tray/host_watch.hpp"
#include "tray/settings_window.hpp"
#include "tray/tray_state.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include "tray/recovery.hpp"
#include "tray/tray_text.hpp"

#include <cstdio>
#include <string>

namespace {

// The window class is also the handle the installer uses to ask for an orderly
// exit (FindWindow + WM_CLOSE). It must be a top-level window: a message-only
// window receives neither the session-end broadcast nor FindWindow.
// Kept in include/fusion/tray_settings_request.hpp so the TIP and the tray derive the
// same private, versioned, user-and-session-scoped names without including each other.
constexpr const wchar_t *tray_window_class = fusion::tray_settings::kTrayWindowClass;
constexpr UINT tray_callback_message = WM_APP + 1;
constexpr UINT_PTR poll_timer = 1;
constexpr UINT poll_interval_ms = 2000;
constexpr UINT command_restart = 1;
constexpr UINT command_open_logs = 2;
constexpr UINT command_exit = 3;
constexpr UINT command_settings = 4;
constexpr wchar_t restart_marker_name[] = L"restart-in-progress";

const fusion::tray::TrayText *g_text = nullptr;
fusion::tray::Watch g_watch;
fusion::tray::Recovery g_recovery;
fusion::tray::RestartProcess g_restart;
NOTIFYICONDATAW g_icon{};
HICON g_icon_running = nullptr;
HICON g_icon_absent = nullptr;
std::wstring g_version_dir;
bool g_session_ending = false;
bool g_icon_added = false;
UINT g_taskbar_created = 0;
UINT g_settings_request_message = 0;
UINT g_settings_availability_message = 0;
unsigned long g_last_pid = 0;

std::wstring module_directory() {
  wchar_t path[MAX_PATH * 4];
  const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
  if (length == 0 || length >= std::size(path)) {
    return {};
  }
  std::wstring full(path, length);
  const std::size_t slash = full.find_last_of(L'\\');
  if (slash == std::wstring::npos) {
    return {};
  }
  return full.substr(0, slash);
}

std::wstring parent_directory(const std::wstring &path) {
  const std::size_t slash = path.find_last_of(L'\\');
  if (slash == std::wstring::npos) {
    return {};
  }
  return path.substr(0, slash);
}

std::wstring local_app_data() {
  wchar_t buffer[MAX_PATH * 4];
  const DWORD length =
      GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, static_cast<DWORD>(std::size(buffer)));
  if (length == 0 || length >= std::size(buffer)) {
    return {};
  }
  return std::wstring(buffer, length);
}

// The marker restart-host.ps1 writes for the duration of a manual or automatic restart (and
// that install/uninstall write around their own Host stop). It exists only to
// tell "the Host is being restarted on purpose" apart from "the Host died".
std::wstring restart_marker_path() {
  const std::wstring base = local_app_data();
  if (base.empty()) {
    return {};
  }
  return base + L"\\fusion-tray\\" + restart_marker_name;
}

bool restart_in_progress() {
  const std::wstring path = restart_marker_path();
  if (path.empty()) {
    return false;
  }
  WIN32_FILE_ATTRIBUTE_DATA data{};
  if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
    return false;
  }
  ULARGE_INTEGER written{};
  written.LowPart = data.ftLastWriteTime.dwLowDateTime;
  written.HighPart = data.ftLastWriteTime.dwHighDateTime;
  FILETIME now{};
  GetSystemTimeAsFileTime(&now);
  ULARGE_INTEGER current{};
  current.LowPart = now.dwLowDateTime;
  current.HighPart = now.dwHighDateTime;
  if (current.QuadPart <= written.QuadPart) {
    return true; // clock moved backwards: trust the marker rather than alarm
  }
  const ULONGLONG age_ms = (current.QuadPart - written.QuadPart) / 10000ull;
  return fusion::tray::marker_is_fresh(age_ms);
}

void update_status(bool running, unsigned long pid) {
  g_last_pid = pid;
  wchar_t tip[128];
  if (running) {
    g_text->format_running(tip, pid);
  } else {
    wcscpy_s(tip, g_text->absent);
  }
  g_icon.uFlags = NIF_ICON | NIF_TIP;
  g_icon.hIcon = running ? g_icon_running : g_icon_absent;
  wcscpy_s(g_icon.szTip, tip);
  if (g_icon_added) {
    Shell_NotifyIconW(NIM_MODIFY, &g_icon);
  }
}

// Adds the icon with every field it needs. Called at startup and again when
// Explorer restarts: the previous icon belonged to the old shell, and the flags
// left behind by a balloon (NIF_INFO) are not the ones NIM_ADD needs.
void add_icon(HWND window) {
  const bool running = g_watch.state() == fusion::tray::HostState::Running;
  g_icon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
  g_icon.uCallbackMessage = tray_callback_message;
  g_icon.hIcon = running ? g_icon_running : g_icon_absent;
  if (running && g_last_pid != 0) {
    g_text->format_running(g_icon.szTip, g_last_pid);
  } else if (running) {
    wcscpy_s(g_icon.szTip, g_text->running);
  } else if (g_watch.state() == fusion::tray::HostState::Absent) {
    wcscpy_s(g_icon.szTip, g_text->absent);
  } else {
    wcscpy_s(g_icon.szTip, g_text->checking);
  }
  g_icon.hWnd = window;
  g_icon_added = Shell_NotifyIconW(NIM_ADD, &g_icon) != FALSE;
}

void notify_host_stopped() {
  if (!g_icon_added) {
    return;
  }
  g_icon.uFlags = NIF_INFO;
  wcscpy_s(g_icon.szInfoTitle, g_text->balloon_title);
  g_text->format_balloon(g_icon.szInfo);
  g_icon.dwInfoFlags = NIIF_WARNING;
  Shell_NotifyIconW(NIM_MODIFY, &g_icon);
}

void open_log_folder() {
  const std::wstring base = local_app_data();
  if (base.empty()) {
    return;
  }
  const std::wstring folder = base + L"\\fusion-host";
  // Creating the directory does not enable logging: the Host writes only under
  // FUSION_HOST_DIAGNOSTICS, and host-diagnostics.ps1 -Status reports the real
  // state of the running process.
  CreateDirectoryW(folder.c_str(), nullptr);
  ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void restart_host() {
  if (g_session_ending || restart_in_progress() || g_restart.busy())
    return;
  g_recovery.intentional_stop();
  g_restart.launch(g_version_dir, fusion::tray::Action::None, 0);
}

// The settings client carries its own .NET and Windows App SDK runtimes in bin/settings.
std::wstring settings_executable() { return g_version_dir + L"\\bin\\settings\\FusionSettings.exe"; }

// One in-flight launch at a time: a second click while the process is still starting must
// not stack another window, and a launch that failed or exited must not lock the action.
fusion::tray::LaunchGuard g_settings_launch;

void open_settings() {
  if (g_version_dir.empty()) {
    MessageBoxW(nullptr, g_text->no_directory, g_text->error_title,
                MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
    return;
  }
  const ULONGLONG now = GetTickCount64();
  const std::wstring executable = settings_executable();
  DWORD session = 0;
  if (ProcessIdToSessionId(GetCurrentProcessId(), &session) != 0) {
    // The intended instance is this exact executable, in this session, on the production
    // endpoint. An older version directory, a development copy or a test instance started
    // with --pipe-name is not it, and is never raised as if it were.
    const fusion::tray::SettingsInstance instance =
        fusion::tray::find_settings_instance(executable, session);
    const bool found = instance.window != nullptr;
    const bool activated = found && fusion::tray::activate_window(instance.window);
    switch (fusion::tray::decide_settings_action(found, activated)) {
    case fusion::tray::SettingsAction::Activate:
      g_settings_launch.clear();
      return;
    case fusion::tray::SettingsAction::NotifyOnly:
      // The window exists but Windows refused the foreground change. Launching again would
      // only add a second window, so ask for attention instead.
      g_settings_launch.clear();
      fusion::tray::request_attention(instance.window);
      return;
    case fusion::tray::SettingsAction::Launch:
      break;
    }
  }
  // Only the launch path is guarded: a click while the previous process is still starting
  // must not stack another window.
  if (g_settings_launch.pending(now)) {
    return;
  }
  SHELLEXECUTEINFOW info{};
  info.cbSize = sizeof(info);
  info.fMask = SEE_MASK_NOCLOSEPROCESS;
  info.lpVerb = L"open";
  info.lpFile = executable.c_str();
  info.lpDirectory = g_version_dir.c_str();
  info.nShow = SW_SHOWNORMAL;
  if (!ShellExecuteExW(&info)) {
    MessageBoxW(nullptr, g_text->launch_failed, g_text->error_title,
                MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
    return;
  }
  g_settings_launch.started(info.hProcess, now);
}

// Publish readiness to the candidate windows of this installation, user and session.
// Availability belongs to this live tray instance: withdrawing it on exit or session end
// removes the gear without any TIP-side fallback or process launch.
void publish_settings_availability(HWND window, bool available) {
  // Readiness is a property of the live tray window: set it when ready, and remove it
  // before broadcasting a withdrawal so a TIP checking the still-existing window during
  // exit or a pending session end sees it as unavailable.
  fusion::tray_settings::set_tray_ready(window, available);
  if (g_settings_availability_message == 0)
    return;
  PostMessageW(HWND_BROADCAST, g_settings_availability_message, available ? 1 : 0, 0);
}

void exit_tray(HWND window) {
  publish_settings_availability(window, false);
  if (g_icon_added) {
    Shell_NotifyIconW(NIM_DELETE, &g_icon);
    g_icon_added = false;
  }
  DestroyWindow(window);
}

void poll() {
  using namespace fusion::tray;
  const bool busy = g_restart.busy();
  const bool suppressed = g_session_ending || restart_in_progress();
  if (suppressed)
    g_recovery.intentional_stop();
  const auto observation = observe_host();
  if (!observation.verified)
    return;
  const auto previous = g_last_pid;
  const auto step = g_watch.observe(observation.running, observation.pid, suppressed);
  if (step.changed || step.identity_changed)
    update_status(observation.running, observation.pid);
  const auto scope = current_user_sid() + L"-" + std::to_wstring(current_session_id());
  const auto action = g_recovery.poll(GetTickCount64(), previous, observation.running,
      observation.running && unhealthy(scope, observation.pid), suppressed, busy);
  switch (action) {
  case Action::Unhealthy:
  case Action::Exited: {
    const auto pid = observation.running ? observation.pid : g_recovery.exited_pid();
    if (!g_restart.launch(g_version_dir, action, pid)) {
      char line[192];
      std::snprintf(line, sizeof(line),
          "reason=%s old_pid=%lu signalled=0 exited=0 waited_ms=0 forced=0 forced_pids=none "
          "dump=none new_pid=0 exit=launch_failed", observation.running ? "unhealthy" : "exited", pid);
      recovery_log(local_app_data(), line);
    }
    break;
  }
  case Action::CapReached:
    recovery_log(local_app_data(), "cap_reached");
    notify_host_stopped();
    break;
  case Action::Suppressed:
  case Action::InProgress:
    recovery_log(local_app_data(), busy ? "trigger_skipped reason=restart_in_progress"
                                        : "trigger_skipped reason=suppressed");
    break;
  case Action::None:
    break;
  }
}

void menu_action(HWND window, UINT command) {
  switch (command) {
  case command_settings: open_settings(); break;
  case command_restart: restart_host(); break;
  case command_open_logs: open_log_folder(); break;
  case command_exit: exit_tray(window); break;
  }
}

void show_menu(HWND window, POINT point) {
  wchar_t status[128];
  if (g_watch.state() == fusion::tray::HostState::Running) {
    g_text->format_running(status, g_last_pid);
  } else if (g_watch.state() == fusion::tray::HostState::Absent) {
    wcscpy_s(status, g_text->absent);
  } else {
    wcscpy_s(status, g_text->checking);
  }
  HMENU menu = CreatePopupMenu();
  if (menu == nullptr) {
    return;
  }
  AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, status);
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, command_settings, g_text->settings);
  fusion::tray::begin_application_menu(window, menu,
      !g_session_ending && g_watch.state() == fusion::tray::HostState::Running);
  AppendMenuW(menu, MF_STRING, command_restart, g_text->restart);
  AppendMenuW(menu, MF_STRING, command_open_logs, g_text->logs);
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, command_exit, g_text->exit);
  // Without this pair the menu can stay open after the click that dismissed it.
  SetForegroundWindow(window);
  const auto command = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN |
      TPM_RETURNCMD | TPM_NONOTIFY, point.x, point.y, 0, window, nullptr);
  fusion::tray::end_application_menu(window, g_session_ending ? 0 : command);
  PostMessageW(window, WM_NULL, 0, 0);
  DestroyMenu(menu);
  if (!g_session_ending)
    menu_action(window, command);
}

LRESULT CALLBACK tray_window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  if (g_taskbar_created != 0 && message == g_taskbar_created) {
    // Explorer restarted: the previous icon belonged to the old shell.
    add_icon(window);
    return 0;
  }
  if (g_settings_request_message != 0 && message == g_settings_request_message) {
    // The message name carries installation version, user SID and session; only a payload-free
    // request is honoured. This is the tray's own Settings action, not a new launch path:
    // open_settings() still enforces the existing SettingsInstance policy and LaunchGuard.
    if (wparam == 0 && lparam == 0 && !g_session_ending &&
        fusion::tray_settings::is_tray_ready(window))
      open_settings();
    return 0;
  }
  switch (message) {
  case WM_TIMER:
    if (wparam == poll_timer) {
      poll();
    }
    return 0;
  case tray_callback_message:
    switch (LOWORD(lparam)) {
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
      // Left click is the settings entry point; the context menu stays on the right
      // button so every existing action keeps its place.
      open_settings();
      return 0;
    case WM_RBUTTONUP:
    case WM_CONTEXTMENU: {
      POINT point{};
      if (GetCursorPos(&point)) {
        show_menu(window, point);
      }
      return 0;
    }
    default:
      return 0;
    }
  case WM_COMMAND:
    menu_action(window, LOWORD(wparam));
    return 0;
  case WM_QUERYENDSESSION:
    // Ending the session is not a Host failure: suppress the balloon and let the
    // session end proceed.
    g_recovery.intentional_stop();
    g_session_ending = true;
    publish_settings_availability(window, false);
    return TRUE;
  case WM_ENDSESSION:
    if (wparam != 0) {
      g_session_ending = true;
      exit_tray(window);
      return 0;
    }
    // The session end was cancelled - another application vetoed it, or Windows
    // aborted it after this process had already been told the session was ending.
    // Stop suppressing and drop the baseline: an exit that happened during the
    // attempt is not a fresh failure to report, and the Host's own cancellation
    // trigger starts it again. A later real exit is eligible for recovery.
    g_session_ending = false;
    publish_settings_availability(window, true);
    g_watch.reset();
    g_last_pid = 0;
    poll();
    return 0;
  case WM_CLOSE:
    exit_tray(window);
    return 0;
  case WM_DESTROY:
    PostQuitMessage(0);
    return 0;
  default:
    return DefWindowProcW(window, message, wparam, lparam);
  }
}

int print_status() {
  const fusion::tray::HostObservation observation = fusion::tray::observe_host();
  if (!observation.verified) {
    std::fputs("host=unknown\n", stdout);
    return 2;
  }
  if (observation.running) {
    std::printf("host=running pid=%lu\n", observation.pid);
    return 0;
  }
  std::fputs("host=absent\n", stdout);
  return 1;
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR, int) {
  bool status_only = false;
  int argument_count = 0;
  LPWSTR *arguments = CommandLineToArgvW(GetCommandLineW(), &argument_count);
  if (arguments != nullptr) {
    for (int index = 1; index < argument_count; ++index) {
      if (_wcsicmp(arguments[index], L"--status") == 0) {
        status_only = true;
      }
    }
    LocalFree(arguments);
  }
  if (status_only) {
    return print_status();
  }

  g_text = &fusion::tray::tray_text(GetUserDefaultUILanguage());

  // Single instance per user x session. The name carries both so the object is
  // unambiguous; `Local\` is already per-session. A second instance exits
  // quietly (0) - the logon task may start one while another is alive.
  const std::wstring sid = fusion::tray::current_user_sid();
  if (sid.empty()) {
    return 1; // fail closed: without an identity there is nothing to scope to
  }
  const std::wstring mutex_name = L"Local\\FusionTray-" + sid + L"-" +
                                  std::to_wstring(fusion::tray::current_session_id());
  HANDLE mutex = CreateMutexW(nullptr, TRUE, mutex_name.c_str());
  if (mutex == nullptr) {
    return 1; // an existing object this principal may not open: do not run blind
  }
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    CloseHandle(mutex);
    return 0;
  }

  const std::wstring exe_directory = module_directory();
  g_version_dir = parent_directory(exe_directory); // <version>\bin -> <version>
  const std::wstring request_dir =
      fusion::tray_settings::version_dir_of(GetModuleHandleW(nullptr));
  const std::wstring request_scope = fusion::tray_settings::scope_suffix();
  g_settings_request_message =
      fusion::tray_settings::request_message(request_dir, request_scope);
  g_settings_availability_message =
      fusion::tray_settings::availability_message(request_dir, request_scope);
  g_icon_running = LoadIconW(nullptr, IDI_APPLICATION);
  g_icon_absent = LoadIconW(nullptr, IDI_WARNING);

  WNDCLASSEXW window_class{};
  window_class.cbSize = sizeof(window_class);
  window_class.lpfnWndProc = tray_window_proc;
  window_class.hInstance = instance;
  window_class.lpszClassName = tray_window_class;
  if (RegisterClassExW(&window_class) == 0) {
    CloseHandle(mutex);
    return 1;
  }
  HWND window = CreateWindowExW(0, tray_window_class, L"Fusion", WS_OVERLAPPED, 0, 0, 0, 0, nullptr,
                                nullptr, instance, nullptr);
  if (window == nullptr) {
    CloseHandle(mutex);
    return 1;
  }

  g_icon.cbSize = sizeof(g_icon);
  g_icon.hWnd = window;
  g_icon.uID = 1;
  g_icon.uCallbackMessage = tray_callback_message;
  g_icon.hIcon = g_icon_absent;
  wcscpy_s(g_icon.szTip, g_text->checking);
  g_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
  add_icon(window);

  // Establish the baseline immediately, then poll on a low-frequency timer: the
  // notification is bounded, not per key, and 2 s is well inside "noticeable".
  poll();
  SetTimer(window, poll_timer, poll_interval_ms, nullptr);
  publish_settings_availability(window, true);

  MSG message{};
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  if (g_icon_added) {
    Shell_NotifyIconW(NIM_DELETE, &g_icon);
  }
  CloseHandle(mutex);
  return 0;
}
