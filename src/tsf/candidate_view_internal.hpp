#pragma once

// Private helpers shared by the CandidateView translation units. Not part of include/fusion/
// and never included by tests or other modules.

#include "tsf/candidate_view.hpp"
#include "tsf/candidate_view_shapes.hpp"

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

// Every owned GDI object is released by the caller; stock objects are never deleted.
// Defined once for the panel and the full-text detail box (R75 C1).
struct ScopedBrush {
  HBRUSH handle = nullptr;
  explicit ScopedBrush(COLORREF color) : handle(CreateSolidBrush(color)) {}
  ~ScopedBrush() {
    if (handle != nullptr)
      DeleteObject(handle);
  }
  ScopedBrush(const ScopedBrush &) = delete;
  ScopedBrush &operator=(const ScopedBrush &) = delete;
};

struct ScopedPen {
  HPEN handle = nullptr;
  explicit ScopedPen(COLORREF color, int width = 1)
      : handle(CreatePen(PS_SOLID, (std::max)(1, width), color)) {}
  ~ScopedPen() {
    if (handle != nullptr)
      DeleteObject(handle);
  }
  ScopedPen(const ScopedPen &) = delete;
  ScopedPen &operator=(const ScopedPen &) = delete;
};

inline void fill_rect(HDC dc, const LayoutRect &rect, COLORREF color) {
  if (rect.empty())
    return;
  ScopedBrush brush(color);
  RECT cell = to_rect(rect);
  if (brush.handle != nullptr)
    FillRect(dc, &cell, brush.handle);
}

// One shared paint sequence for both surfaces: fill the whole rectangle with the panel
// background, draw all content, then draw the one-pixel outline last so no element can cover
// it and no pixel stays unpainted outside a rounded corner. The outline radius is the window's
// own DWM rounding radius (8 DIP) when rounding is applied.
inline void draw_surface_outline(HDC dc, const LayoutRect &rect, COLORREF border, int radius,
                                 bool rounded) {
  if (dc == nullptr || rect.empty())
    return;
  RECT cell = to_rect(rect);
  ScopedPen pen(border);
  HGDIOBJ previous_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
  HGDIOBJ previous_pen = pen.handle != nullptr ? SelectObject(dc, pen.handle) : nullptr;
  if (rounded)
    RoundRect(dc, cell.left, cell.top, cell.right, cell.bottom, radius * 2, radius * 2);
  else
    Rectangle(dc, cell.left, cell.top, cell.right, cell.bottom);
  if (previous_pen != nullptr)
    SelectObject(dc, previous_pen);
  if (previous_brush != nullptr)
    SelectObject(dc, previous_brush);
}

template <typename Content>
inline void paint_surface(HDC dc, const LayoutRect &rect, COLORREF background, COLORREF border,
                          int radius, bool rounded, Content &&content) {
  fill_rect(dc, rect, background);
  content();
  draw_surface_outline(dc, rect, border, radius, rounded);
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
