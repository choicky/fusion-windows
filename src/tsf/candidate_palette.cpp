#include "tsf/candidate_palette.hpp"

#include <algorithm>
#include <cmath>

namespace fusion::tsf {
namespace {

COLORREF sys_color(int index) { return GetSysColor(index); }

bool registry_dword(const wchar_t *path, const wchar_t *name, DWORD &value) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_READ, &key) != ERROR_SUCCESS)
    return false;
  DWORD type = 0;
  DWORD size = sizeof(value);
  const bool ok = RegQueryValueExW(key, name, nullptr, &type,
                                   reinterpret_cast<BYTE *>(&value), &size) == ERROR_SUCCESS &&
                  type == REG_DWORD && size == sizeof(value);
  RegCloseKey(key);
  return ok;
}

bool high_contrast_active() {
  using GetHighContrastStateFn = BOOL(WINAPI *)(UINT *);
  static const auto get_state = [] {
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    return user32 != nullptr ? reinterpret_cast<GetHighContrastStateFn>(
                                   GetProcAddress(user32, "GetHighContrastState"))
                             : nullptr;
  }();
  if (get_state != nullptr) {
    UINT state = 0;
    if (get_state(&state))
      return state != 0;
  }
  HIGHCONTRASTW info{};
  info.cbSize = sizeof(info);
  return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(info), &info, 0) != 0 &&
         (info.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

bool windows_11_or_later() {
  using RtlGetVersionFn = LONG(WINAPI *)(PRTL_OSVERSIONINFOW);
  static const auto get_version = [] {
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll != nullptr ? reinterpret_cast<RtlGetVersionFn>(
                                  GetProcAddress(ntdll, "RtlGetVersion"))
                            : nullptr;
  }();
  if (get_version == nullptr)
    return false;
  RTL_OSVERSIONINFOW info{};
  info.dwOSVersionInfoSize = sizeof(info);
  return get_version(&info) >= 0 && info.dwBuildNumber >= 22000;
}

} // namespace

double srgb_luminance(COLORREF color) {
  const auto linear = [](unsigned char channel) {
    const double c = channel / 255.0;
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * linear(GetRValue(color)) + 0.7152 * linear(GetGValue(color)) +
         0.0722 * linear(GetBValue(color));
}

double contrast_ratio(COLORREF a, COLORREF b) {
  const double la = srgb_luminance(a);
  const double lb = srgb_luminance(b);
  const double lighter = (std::max)(la, lb);
  const double darker = (std::min)(la, lb);
  return (lighter + 0.05) / (darker + 0.05);
}

COLORREF contrasting_text_on(COLORREF accent) {
  const double luminance = srgb_luminance(accent);
  const double against_black = (luminance + 0.05) / 0.05;
  const double against_white = 1.05 / (luminance + 0.05);
  return against_white > against_black ? RGB(255, 255, 255) : RGB(0, 0, 0);
}

COLORREF blend_color(COLORREF base, COLORREF over, unsigned char alpha) {
  const unsigned a = alpha;
  const unsigned inv = 255 - a;
  const auto mix = [a, inv](unsigned char under, unsigned char top) {
    return static_cast<BYTE>((under * inv + top * a + 127) / 255);
  };
  return RGB(mix(GetRValue(base), GetRValue(over)),
             mix(GetGValue(base), GetGValue(over)),
             mix(GetBValue(base), GetBValue(over)));
}

CandidatePalette resolve_candidate_palette() {
  CandidatePalette palette;
  if (high_contrast_active()) {
    const COLORREF window = sys_color(COLOR_WINDOW);
    const COLORREF window_text = sys_color(COLOR_WINDOWTEXT);
    palette.background = window;
    palette.border = window_text;
    palette.text = window_text;
    palette.index = window_text;
    palette.comment = window_text;
    palette.selection = sys_color(COLOR_HIGHLIGHT);
    palette.on_selection = sys_color(COLOR_HIGHLIGHTTEXT);
    palette.icon = window_text;
    palette.disabled = sys_color(COLOR_GRAYTEXT);
    palette.indicator = window_text;
    palette.scroll_track = sys_color(COLOR_SCROLLBAR);
    palette.scroll_thumb = window_text;
    palette.high_contrast = true;
    palette.dark = contrast_ratio(window, RGB(0, 0, 0)) < contrast_ratio(window, RGB(255, 255, 255));
    palette.rounded = false;
    palette.shadow = false;
    return palette;
  }

  DWORD use_light = 1;
  if (registry_dword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", use_light))
    palette.dark = use_light == 0;

  if (palette.dark) {
    palette.background = RGB(0x2C, 0x2C, 0x2C);
    palette.border = blend_color(palette.background, RGB(255, 255, 255), 20);
    palette.text = RGB(0xF2, 0xF2, 0xF2);
    palette.index = RGB(0x9E, 0x9E, 0x9E);
    palette.comment = RGB(0xB8, 0xB8, 0xB8);
    palette.icon = palette.text;
    palette.disabled = RGB(0x70, 0x70, 0x70);
    palette.indicator = RGB(0x80, 0x80, 0x80);
    palette.scroll_track = RGB(0x3C, 0x3C, 0x3C);
    palette.scroll_thumb = RGB(0x70, 0x70, 0x70);
  } else {
    palette.background = RGB(0xFB, 0xFB, 0xFB);
    palette.border = blend_color(palette.background, RGB(0, 0, 0), 20);
    palette.text = RGB(0x1A, 0x1A, 0x1A);
    palette.index = RGB(0x8A, 0x8A, 0x8A);
    palette.comment = RGB(0x70, 0x70, 0x70);
    palette.icon = palette.text;
    palette.disabled = RGB(0xB0, 0xB0, 0xB0);
    palette.indicator = RGB(0xA0, 0xA0, 0xA0);
    palette.scroll_track = RGB(0xF0, 0xF0, 0xF0);
    palette.scroll_thumb = RGB(0xC8, 0xC8, 0xC8);
  }

  DWORD accent = 0;
  if (registry_dword(L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", accent) &&
      accent != 0) {
    // DWM stores 0xAABBGGRR. Ignore the alpha channel; the selection block is opaque.
    palette.selection = RGB(accent & 0xFF, (accent >> 8) & 0xFF, (accent >> 16) & 0xFF);
  } else {
    palette.selection = sys_color(COLOR_HIGHLIGHT);
  }
  palette.on_selection = contrasting_text_on(palette.selection);

  const bool win11 = windows_11_or_later();
  palette.rounded = win11;
  palette.shadow = win11;
  return palette;
}

} // namespace fusion::tsf
