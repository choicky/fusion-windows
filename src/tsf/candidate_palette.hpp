#pragma once

// One appearance authority for the candidate panel and the full-text detail box (R75/D093).
// Reads system state without changing process-wide theme mode, DPI awareness or library state,
// and never touches the installed product's registry values other than read-only queries.

#include "tsf/candidate_layout.hpp"

#include <windows.h>

namespace fusion::tsf {

struct CandidatePalette {
  COLORREF background = RGB(0xFB, 0xFB, 0xFB);
  COLORREF border = RGB(0x00, 0x00, 0x00); // already blended with the background
  COLORREF text = RGB(0x1A, 0x1A, 0x1A);
  COLORREF index = RGB(0x8A, 0x8A, 0x8A);
  COLORREF comment = RGB(0x70, 0x70, 0x70);
  COLORREF selection = RGB(0x00, 0x67, 0xC0);
  COLORREF on_selection = RGB(0xFF, 0xFF, 0xFF);
  COLORREF icon = RGB(0x1A, 0x1A, 0x1A);
  COLORREF disabled = RGB(0xB0, 0xB0, 0xB0);
  COLORREF indicator = RGB(0xA0, 0xA0, 0xA0);
  COLORREF scroll_track = RGB(0xF0, 0xF0, 0xF0);
  COLORREF scroll_thumb = RGB(0xC8, 0xC8, 0xC8);
  bool dark = false;
  bool high_contrast = false;
  bool rounded = true;
  bool shadow = true;
};

// Raw system appearance inputs. Reading them is separate from building the palette so both
// surfaces, the tests and the PNG renders can share one pure decision without changing the
// machine's theme, accent or High Contrast state. Missing or inaccessible inputs stay at
// their documented fallback values (light theme, system selection colours).
struct SystemAppearance {
  bool high_contrast = false;
  bool theme_known = false;
  bool light_theme = true;
  bool accent_known = false;
  COLORREF accent = 0;
  // Raw system accent palette (X1): the 32-byte REG_BINARY AccentPalette value, eight RGBA
  // entries in the order Light3, Light2, Light1, base, Dark1, Dark2, Dark3, complement.
  // Kept raw here so build_candidate_palette alone decides which shade a theme uses. Any
  // other type or size is rejected and leaves accent_palette_known false.
  bool accent_palette_known = false;
  COLORREF accent_light3 = 0;
  COLORREF accent_light2 = 0;
  COLORREF accent_light1 = 0;
  COLORREF accent_base = 0;
  COLORREF accent_dark1 = 0;
  COLORREF accent_dark2 = 0;
  COLORREF accent_dark3 = 0;
  COLORREF accent_complement = 0;
  COLORREF window = RGB(0xFB, 0xFB, 0xFB);
  COLORREF window_text = RGB(0x1A, 0x1A, 0x1A);
  COLORREF highlight = RGB(0x00, 0x67, 0xC0);
  COLORREF highlight_text = RGB(0xFF, 0xFF, 0xFF);
  COLORREF gray_text = RGB(0x6D, 0x6D, 0x6D);
  COLORREF scrollbar = RGB(0xF0, 0xF0, 0xF0);
  bool windows_11 = false;
};

// Read the current system values without modifying any process or machine state.
SystemAppearance read_system_appearance();

// Validate and decode one registry value as the system accent palette: exactly 32 bytes of
// REG_BINARY (eight RGBA entries, Light3, Light2, Light1, base, Dark1, Dark2, Dark3,
// complement). Any other type or size is rejected and leaves `appearance` unchanged.
bool parse_accent_palette(DWORD type, const void *data, DWORD size,
                          SystemAppearance &appearance);

// Pure builder from the read values. High Contrast overrides both palettes with
// Window/WindowText, Highlight/HighlightText, GrayText and WindowText outlines.
CandidatePalette build_candidate_palette(const SystemAppearance &appearance);

// Convenience: read the current system and build the palette.
CandidatePalette resolve_candidate_palette();

// One colour decision for both surfaces: body text, the smaller index or the comment, with
// the selection palette overriding every role on the selected block.
COLORREF text_color_for(const CandidatePalette &palette, TextRole role, bool selected);

// sRGB relative luminance and WCAG contrast ratio, per the accepted design's formula.
double srgb_luminance(COLORREF color);
double contrast_ratio(COLORREF a, COLORREF b);
// Whichever of black and white gives the greater contrast against `accent` (>= sqrt(21) > 4.5).
COLORREF contrasting_text_on(COLORREF accent);

// Blend `over` onto `base` at `alpha` (0..255), used for the 8% border.
COLORREF blend_color(COLORREF base, COLORREF over, unsigned char alpha);

} // namespace fusion::tsf
