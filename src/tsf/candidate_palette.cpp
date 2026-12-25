#include "tsf/candidate_palette.hpp"

#include <algorithm>
#include <cmath>

namespace fusion::tsf {
namespace {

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

COLORREF text_color_for(const CandidatePalette &palette, TextRole role, bool selected) {
  if (selected)
    return palette.on_selection;
  switch (role) {
  case TextRole::Index:
    return palette.index;
  case TextRole::Comment:
    return palette.comment;
  case TextRole::Body:
  default:
    return palette.text;
  }
}

SystemAppearance read_system_appearance() {
  SystemAppearance appearance;
  appearance.high_contrast = high_contrast_active();
  appearance.window = GetSysColor(COLOR_WINDOW);
  appearance.window_text = GetSysColor(COLOR_WINDOWTEXT);
  appearance.highlight = GetSysColor(COLOR_HIGHLIGHT);
  appearance.highlight_text = GetSysColor(COLOR_HIGHLIGHTTEXT);
  appearance.gray_text = GetSysColor(COLOR_GRAYTEXT);
  appearance.scrollbar = GetSysColor(COLOR_SCROLLBAR);
  appearance.windows_11 = windows_11_or_later();

  DWORD use_light = 1;
  if (registry_dword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", use_light)) {
    appearance.theme_known = true;
    appearance.light_theme = use_light != 0;
  }
  DWORD accent = 0;
  if (registry_dword(L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", accent) &&
      accent != 0) {
    appearance.accent_known = true;
    appearance.accent = RGB(accent & 0xFF, (accent >> 8) & 0xFF, (accent >> 16) & 0xFF);
  }
  return appearance;
}

CandidatePalette build_candidate_palette(const SystemAppearance &appearance) {
  CandidatePalette palette;
  if (appearance.high_contrast) {
    const COLORREF window = appearance.window;
    const COLORREF window_text = appearance.window_text;
    palette.background = window;
    palette.border = window_text;
    palette.text = window_text;
    palette.index = window_text;
    palette.comment = window_text;
    palette.selection = appearance.highlight;
    palette.on_selection = appearance.highlight_text;
    palette.icon = window_text;
    palette.disabled = appearance.gray_text;
    palette.indicator = window_text;
    palette.scroll_track = appearance.scrollbar;
    palette.scroll_thumb = window_text;
    palette.high_contrast = true;
    palette.dark = contrast_ratio(window, RGB(0, 0, 0)) < contrast_ratio(window, RGB(255, 255, 255));
    palette.rounded = false;
    palette.shadow = false;
    return palette;
  }

  palette.dark = appearance.theme_known && !appearance.light_theme;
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

  if (appearance.accent_known && appearance.accent != 0) {
    // The accent block is opaque; only black or white text is chosen for it.
    palette.selection = appearance.accent;
    palette.on_selection = contrasting_text_on(palette.selection);
  } else {
    // Accent unavailable: fall back to the system selection pair.
    palette.selection = appearance.highlight;
    palette.on_selection = appearance.highlight_text;
  }

  palette.rounded = appearance.windows_11;
  // The drop shadow exists on Windows 10 as well as Windows 11 (CS_DROPSHADOW); only High
  // Contrast suppresses it, handled above.
  palette.shadow = true;
  return palette;
}

CandidatePalette resolve_candidate_palette() {
  return build_candidate_palette(read_system_appearance());
}

} // namespace fusion::tsf
