#pragma once

// One appearance authority for the candidate panel and the full-text detail box (R75/D093).
// Reads system state without changing process-wide theme mode, DPI awareness or library state,
// and never touches the installed product's registry values other than read-only queries.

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

// Resolve the current system appearance. High Contrast overrides both palettes with
// Window/WindowText, Highlight/HighlightText, GrayText and WindowText outlines.
CandidatePalette resolve_candidate_palette();

// sRGB relative luminance and WCAG contrast ratio, per the accepted design's formula.
double srgb_luminance(COLORREF color);
double contrast_ratio(COLORREF a, COLORREF b);
// Whichever of black and white gives the greater contrast against `accent` (>= sqrt(21) > 4.5).
COLORREF contrasting_text_on(COLORREF accent);

// Blend `over` onto `base` at `alpha` (0..255), used for the 8% border.
COLORREF blend_color(COLORREF base, COLORREF over, unsigned char alpha);

} // namespace fusion::tsf
