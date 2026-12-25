#pragma once

// The one naming authority for the R75 candidate-window Settings request (D093).
//
// The TIP and FusionTray share only this header; neither includes the other's sources.
// The request is private, versioned, asynchronous and payload-free, and its window message
// name carries the installation version directory, the current user's SID and this session
// id. A live tray window of the exact same installation version proves availability; the
// tray alone performs its existing Settings action. No Host message, protocol change,
// process launch or extra AppContainer grant is involved.

#include <windows.h>
#include <sddl.h>

#include <string>
#include <vector>

namespace fusion::tray_settings {

inline constexpr int kRequestVersion = 1;
inline constexpr wchar_t kTrayWindowClass[] = L"FusionTrayWindow";
// Readiness is owned by the live tray window itself: set when the tray can handle Settings,
// removed before a withdrawal broadcast. The TIP requires this property in both its
// availability check and its request, so an exiting tray or a pending session end is not
// mistaken for an available one while its window still exists.
inline constexpr wchar_t kReadyProperty[] = L"FusionTraySettingsReady-v1";

inline bool set_tray_ready(HWND window, bool ready) {
  if (window == nullptr || !IsWindow(window))
    return false;
  if (ready)
    return SetPropW(window, kReadyProperty, reinterpret_cast<HANDLE>(1)) != 0;
  RemovePropW(window, kReadyProperty);
  return true;
}

inline bool is_tray_ready(HWND window) {
  return window != nullptr && IsWindow(window) && GetPropW(window, kReadyProperty) != nullptr;
}

// One token-to-SID helper shared by the TIP scope and tray verification.
inline std::wstring token_user_sid(HANDLE token) {
  if (token == nullptr)
    return {};
  DWORD needed = 0;
  if (!GetTokenInformation(token, TokenUser, nullptr, 0, &needed) &&
      GetLastError() != ERROR_INSUFFICIENT_BUFFER)
    return {};
  std::vector<unsigned char> buffer(needed);
  if (!GetTokenInformation(token, TokenUser, buffer.data(), needed, &needed))
    return {};
  const auto *user = reinterpret_cast<const TOKEN_USER *>(buffer.data());
  wchar_t *sid_text = nullptr;
  std::wstring sid;
  if (ConvertSidToStringSidW(user->User.Sid, &sid_text) != 0) {
    sid = sid_text;
    LocalFree(sid_text);
  }
  return sid;
}

// The version directory (`<install>\<version>`) derived from the caller's own module:
// FusionTsf.dll in a host application and FusionTray.exe both live in `<install>\<version>\bin`.
inline std::wstring version_dir_of(HMODULE module) {
  wchar_t path[MAX_PATH * 4] = {};
  const DWORD length = GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path)));
  if (length == 0 || length >= std::size(path))
    return {};
  const std::wstring full(path, length);
  const std::size_t bin_slash = full.find_last_of(L'\\');
  if (bin_slash == std::wstring::npos)
    return {};
  const std::size_t version_slash = full.find_last_of(L'\\', bin_slash - 1);
  if (version_slash == std::wstring::npos)
    return {};
  return full.substr(0, version_slash);
}

// Same-user, same-session scope shared by the request and availability notifications.
inline std::wstring scope_suffix() {
  DWORD session = 0;
  if (ProcessIdToSessionId(GetCurrentProcessId(), &session) == 0)
    return {};
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
    return {};
  const std::wstring sid = token_user_sid(token);
  CloseHandle(token);
  if (sid.empty())
    return {};
  return sid + L"-" + std::to_wstring(session);
}

inline std::wstring request_message_name(const std::wstring &version_dir,
                                         const std::wstring &scope) {
  return L"FusionTraySettingsRequest-v" + std::to_wstring(kRequestVersion) + L"-" +
         version_dir + L"-" + scope;
}

inline std::wstring availability_message_name(const std::wstring &version_dir,
                                              const std::wstring &scope) {
  return L"FusionTraySettingsAvailability-v" + std::to_wstring(kRequestVersion) + L"-" +
         version_dir + L"-" + scope;
}

// Registered once per process by Windows; all callers in the same version/user/session get
// the same atom. Empty name means no verified identity, i.e. no gear.
inline UINT request_message(const std::wstring &version_dir, const std::wstring &scope) {
  if (version_dir.empty() || scope.empty())
    return 0;
  return RegisterWindowMessageW(request_message_name(version_dir, scope).c_str());
}

inline UINT availability_message(const std::wstring &version_dir, const std::wstring &scope) {
  if (version_dir.empty() || scope.empty())
    return 0;
  return RegisterWindowMessageW(availability_message_name(version_dir, scope).c_str());
}

} // namespace fusion::tray_settings
