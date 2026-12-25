#pragma once

// Private helpers shared by the CandidateView translation units. Not part of include/fusion/
// and never included by tests or other modules.

#include "tsf/candidate_view.hpp"

#include <windows.h>

#include <algorithm>
#include <string>

namespace fusion::tsf::candidate_view_detail {

constexpr wchar_t kWindowClassName[] = L"FusionCandidateWindow";
constexpr wchar_t kTipClassName[] = L"FusionCandidateTip";

constexpr char kDefaultFamily[] = "Microsoft YaHei UI";
constexpr int kDefaultSizePt = 11;
constexpr int kMinSizePt = 6;
constexpr int kMaxSizePt = 48;

constexpr UINT kTipCloseDelayMs = 150;
constexpr int kTipCloseMaxRearms = 6;

inline std::wstring to_wide(const std::string &text) {
  if (text.empty())
    return {};
  const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                        static_cast<int>(text.size()), nullptr, 0);
  if (count <= 0)
    return {};
  std::wstring result(static_cast<std::size_t>(count), L'\0');
  if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
                          result.data(), count) != count)
    return {};
  return result;
}

inline RECT to_rect(const LayoutRect &rect) {
  return RECT{rect.left, rect.top, rect.right, rect.bottom};
}

inline int wrapped_height(HDC dc, const std::wstring &text, int width) {
  RECT cell{0, 0, (std::max)(1, width), 0};
  DrawTextW(dc, text.c_str(), -1, &cell, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
  return cell.bottom - cell.top;
}

inline int scaled(int value, int dpi) { return MulDiv(value, dpi, 96); }

inline int system_dpi() {
  HDC dc = GetDC(nullptr);
  const int dpi = dc != nullptr ? GetDeviceCaps(dc, LOGPIXELSY) : 0;
  if (dc != nullptr)
    ReleaseDC(nullptr, dc);
  return dpi > 0 ? dpi : 96;
}

inline UINT dpi_for_monitor(HMONITOR monitor) {
  using GetDpiForMonitorFn = HRESULT(WINAPI *)(HMONITOR, int, UINT *, UINT *);
  static const GetDpiForMonitorFn get_dpi_for_monitor = [] {
    const HMODULE shcore = LoadLibraryW(L"shcore.dll");
    return shcore != nullptr ? reinterpret_cast<GetDpiForMonitorFn>(
                                   GetProcAddress(shcore, "GetDpiForMonitor"))
                             : nullptr;
  }();
  if (get_dpi_for_monitor != nullptr && monitor != nullptr) {
    UINT x = 96, y = 96;
    if (SUCCEEDED(get_dpi_for_monitor(monitor, 0, &x, &y)) && x >= 48 && x <= 960)
      return x;
  }
  return static_cast<UINT>(system_dpi());
}

inline UINT dpi_for_window(HWND hwnd) {
  using GetDpiForWindowFn = UINT(WINAPI *)(HWND);
  static const auto get_dpi_for_window = [] {
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    return user32 != nullptr ? reinterpret_cast<GetDpiForWindowFn>(
                                   GetProcAddress(user32, "GetDpiForWindow"))
                             : nullptr;
  }();
  if (get_dpi_for_window != nullptr && hwnd != nullptr)
    return get_dpi_for_window(hwnd);
  return static_cast<UINT>(system_dpi());
}

} // namespace fusion::tsf::candidate_view_detail
