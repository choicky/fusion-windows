// R75/D093: appearance, contrast, control placement, capacity and live-change checks.
//
// All windows are test-owned and all display values are injected through CandidateView's
// narrow display seam. Nothing here changes the machine's display scale, resolution, theme,
// accent, High Contrast state or installed product state.

#include "fusion/backend.hpp"
#include "fusion/tray_settings_request.hpp"
#include "tsf/candidate_layout.hpp"
#include "tsf/candidate_palette.hpp"
#include "tsf/candidate_view.hpp"
#include "tsf/candidate_view_shapes.hpp"
#include "tsf/service.hpp"

#include "candidate_window_layout_detail.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace {

int failures = 0;

POINT g_cursor{0, 0};
BOOL WINAPI read_test_cursor(LPPOINT point) {
  if (point != nullptr)
    *point = g_cursor;
  return TRUE;
}

RECT g_work = RECT{0, 0, 1920, 1080};
int g_dpi = 96;
bool read_test_display(POINT, HWND, RECT &work_area, int &dpi) {
  work_area = g_work;
  dpi = g_dpi;
  return true;
}

void (*g_settings_hook)(void *, std::uint64_t) = nullptr;

HRESULT WINAPI refuse_dwm(HWND, DWORD, LPCVOID, DWORD) { return E_FAIL; }
HRESULT WINAPI accept_dwm(HWND, DWORD, LPCVOID, DWORD) { return S_OK; }

struct DwmCallRecord {
  HWND hwnd = nullptr;
  DWORD attr = 0;
  DWORD value = 0;
};
std::vector<DwmCallRecord> g_dwm_calls;

HRESULT record_dwm_impl(HWND hwnd, DWORD attr, LPCVOID data, DWORD size, bool fail_round,
                        bool fail_border) {
  DWORD value = 0;
  if (data != nullptr && size == sizeof(DWORD))
    value = *static_cast<const DWORD *>(data);
  g_dwm_calls.push_back(DwmCallRecord{hwnd, attr, value});
  if (fail_round && attr == 33)
    return E_FAIL;
  if (fail_border && attr == 34)
    return E_FAIL;
  return S_OK;
}

HRESULT WINAPI record_dwm_ok(HWND hwnd, DWORD attr, LPCVOID data, DWORD size) {
  return record_dwm_impl(hwnd, attr, data, size, false, false);
}
HRESULT WINAPI record_dwm_round_refused(HWND hwnd, DWORD attr, LPCVOID data, DWORD size) {
  return record_dwm_impl(hwnd, attr, data, size, true, false);
}
HRESULT WINAPI record_dwm_border_fail(HWND hwnd, DWORD attr, LPCVOID data, DWORD size) {
  return record_dwm_impl(hwnd, attr, data, size, false, true);
}

bool always_available_tray(void *) { return true; }

fusion::tsf::SystemAppearance render_appearance(bool dark, bool hc) {
  using fusion::tsf::SystemAppearance;
  SystemAppearance appearance;
  appearance.windows_11 = true;
  appearance.theme_known = true;
  appearance.light_theme = !dark;
  appearance.accent_known = true;
  appearance.accent = RGB(0x00, 0x78, 0xD4);
  appearance.accent_palette_known = true;
  appearance.accent_light2 = RGB(0x4C, 0xC2, 0xFF);
  appearance.accent_dark1 = RGB(0x00, 0x67, 0xC0);
  if (hc) {
    appearance.high_contrast = true;
    appearance.window = RGB(0, 0, 0);
    appearance.window_text = RGB(255, 255, 255);
    appearance.highlight = RGB(255, 255, 0);
    appearance.highlight_text = RGB(0, 0, 0);
    appearance.gray_text = RGB(128, 128, 128);
    appearance.scrollbar = RGB(0, 0, 0);
  }
  return appearance;
}

struct PixelSurface {
  HDC dc = nullptr;
  HBITMAP bitmap = nullptr;
  HGDIOBJ old = nullptr;
  std::uint8_t *bits = nullptr;
  int width = 0;
  int height = 0;
  bool create(int w, int h) {
    width = w;
    height = h;
    dc = CreateCompatibleDC(nullptr);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = w;
    info.bmiHeader.biHeight = -h;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void *ptr = nullptr;
    bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &ptr, nullptr, 0);
    if (dc == nullptr || bitmap == nullptr)
      return false;
    bits = static_cast<std::uint8_t *>(ptr);
    old = SelectObject(dc, bitmap);
    return true;
  }
  ~PixelSurface() {
    if (dc != nullptr && old != nullptr)
      SelectObject(dc, old);
    if (bitmap != nullptr)
      DeleteObject(bitmap);
    if (dc != nullptr)
      DeleteDC(dc);
  }
  PixelSurface() = default;
  PixelSurface(const PixelSurface &) = delete;
  PixelSurface &operator=(const PixelSurface &) = delete;
  void prefill(COLORREF color) {
    if (bits == nullptr)
      return;
    const std::uint8_t r = GetRValue(color);
    const std::uint8_t g = GetGValue(color);
    const std::uint8_t b = GetBValue(color);
    for (int i = 0; i < width * height; ++i) {
      std::uint8_t *p = bits + static_cast<std::size_t>(i) * 4;
      p[0] = b;
      p[1] = g;
      p[2] = r;
      p[3] = 0;
    }
  }
  COLORREF pixel(int x, int y) const {
    if (x < 0 || y < 0 || x >= width || y >= height || bits == nullptr)
      return CLR_INVALID;
    const std::uint8_t *p = bits + (static_cast<std::size_t>(y) * width + x) * 4;
    return RGB(p[2], p[1], p[0]);
  }
};

int color_distance(COLORREF a, COLORREF b) {
  return std::abs(static_cast<int>(GetRValue(a)) - static_cast<int>(GetRValue(b))) +
         std::abs(static_cast<int>(GetGValue(a)) - static_cast<int>(GetGValue(b))) +
         std::abs(static_cast<int>(GetBValue(a)) - static_cast<int>(GetBValue(b)));
}

void configure_pixel_view(fusion::tsf::CandidateView &view, bool dark, bool hc) {
  view.set_display_reader(read_test_display);
  view.set_immersive_probe(false);
  view.set_tray_bridge(fusion::tsf::CandidateView::TrayBridge{always_available_tray, nullptr,
                                                              nullptr});
  view.set_appearance_override(render_appearance(dark, hc));
  view.set_dwm_applier(&accept_dwm);
}

bool capture_panel(fusion::tsf::CandidateView &view, PixelSurface &surface) {
  const auto &layout = view.layout();
  if (!surface.create(layout.width, layout.height))
    return false;
  view.paint_panel_surface(surface.dc);
  return true;
}

} // namespace

namespace fusion::tsf {

void TextService::on_candidate_hit(void *, std::uint64_t, CandidateAction, std::int32_t) {
  std::fprintf(stderr, "candidate_appearance: unexpected candidate hit dispatch\n");
  std::abort();
}
void TextService::note_layout_change(void *, std::uint64_t) {}
void TextService::place_candidate_from_anchor(void *, std::uint64_t) {}
void TextService::note_candidate_capacity(void *, std::uint64_t, int) {}
void TextService::on_candidate_settings_request(void *entry, std::uint64_t generation) {
  if (g_settings_hook != nullptr)
    g_settings_hook(entry, generation);
}

} // namespace fusion::tsf

namespace {

using fusion::tsf::CandidatePalette;
using fusion::tsf::LayoutRect;
using fusion::tsf::layout_metrics_for;

bool disjoint(const LayoutRect &a, const LayoutRect &b) {
  return a.empty() || b.empty() || a.right <= b.left || b.right <= a.left ||
         a.bottom <= b.top || b.bottom <= a.top;
}

void check_control_groups(fusion::CandidateLayout arrangement, int dpi, bool pager) {
  const auto metrics = layout_metrics_for(20, dpi);
  const auto measure = [](const std::string &text) {
    return 10 * static_cast<int>(text.size());
  };
  fusion::tsf::LayoutLimits limits;
  limits.max_width = 1920 * dpi / 96;
  limits.max_height = 1080 * dpi / 96;

  fusion::CandidatePage page =
      candidate_window_layout::detail::make_page(arrangement, 5);
  page.has_prev = pager;
  page.has_next = pager;
  page.arrangement = fusion::CandidateArrangement::Page;

  fusion::tsf::LayoutMetrics without = metrics;
  without.allow_settings = false;
  fusion::tsf::LayoutMetrics with = metrics;
  with.allow_settings = true;
  const auto plain = fusion::tsf::layout_candidate_panel(page, measure, without, limits);
  const auto geared = fusion::tsf::layout_candidate_panel(page, measure, with, limits);

  // Capacity is never traded for decoration.
  // Ordinary (non-scroll) pages report zero; a scroll page's capacity is checked below.
  CHECK(plain.row_capacity == geared.row_capacity);
  CHECK(plain.row_capacity == 0);
  // Neither the height nor the number of candidate rows may change when the gear appears.
  CHECK(plain.height == geared.height);
  CHECK(plain.visible_rows == geared.visible_rows);
  CHECK(plain.first_row == geared.first_row);

  CHECK(plain.gear.empty() && plain.separator.empty());
  CHECK(!geared.gear.empty() && !geared.separator.empty());
  CHECK(!geared.prev_paint.empty() && !geared.next_paint.empty());
  CHECK(geared.prev.empty() == !pager);
  CHECK(geared.next.empty() == !pager);
  // All targets are disjoint, and the separator/gaps have no action.
  CHECK(disjoint(geared.gear, geared.prev));
  CHECK(disjoint(geared.gear, geared.next));
  CHECK(disjoint(geared.prev, geared.next));
  CHECK(disjoint(geared.separator, geared.gear));
  // V6: the separator is inset from the top and bottom of its row or band, less when a
  // reduced band cannot hold the full inset.
  CHECK(geared.separator.top == geared.gear.top + metrics.separator_inset);
  CHECK(geared.separator.bottom == geared.gear.bottom - metrics.separator_inset);
  for (std::size_t i = 0; i < geared.slots.size(); ++i) {
    CHECK(disjoint(geared.gear, geared.slots[i]));
    CHECK(disjoint(geared.prev, geared.slots[i]));
    CHECK(disjoint(geared.next, geared.slots[i]));
    const auto hit = fusion::tsf::hit_test_candidate_panel(
        geared, (geared.separator.left + geared.separator.right) / 2,
        (geared.separator.top + geared.separator.bottom) / 2);
    CHECK(!hit.has_value());
  }
  const auto gear_hit = fusion::tsf::hit_test_candidate_panel(
      geared, (geared.gear.left + geared.gear.right) / 2,
      (geared.gear.top + geared.gear.bottom) / 2);
  CHECK(gear_hit.has_value() &&
        gear_hit->kind == fusion::tsf::PanelHit::Kind::Settings && gear_hit->index == -1);

  // With a pager in vertical/scroll the group sits in the band above the candidates;
  // with neither direction it sits beside the first visible row and adds no row.
  if (arrangement != fusion::CandidateLayout::Horizontal) {
    const int first_slot_top = geared.slots[0].top;
    if (pager) {
      CHECK(geared.gear.bottom <= first_slot_top);
    } else {
      CHECK(geared.gear.top >= first_slot_top);
      CHECK(geared.gear.bottom <= first_slot_top + geared.slots[0].bottom -
                                      geared.slots[0].top);
    }
  }
}

bool rect_inside_panel(const fusion::tsf::CandidatePanelLayout &layout,
                      const LayoutRect &rect) {
  return rect.empty() || (rect.left >= 0 && rect.top >= 0 && rect.right <= layout.width &&
                          rect.bottom <= layout.height);
}

bool rects_disjoint(const LayoutRect &a, const LayoutRect &b) {
  return disjoint(a, b);
}

void check_layout_geometry(const fusion::tsf::CandidatePanelLayout &layout, int max_width,
                           int max_height) {
  CHECK(layout.width <= max_width);
  CHECK(layout.height <= max_height);
  for (const auto &slot : layout.slots) {
    if (slot.empty())
      continue;
    CHECK(rect_inside_panel(layout, slot));
    CHECK(rects_disjoint(slot, layout.prev));
    CHECK(rects_disjoint(slot, layout.next));
    CHECK(rects_disjoint(slot, layout.gear));
    CHECK(rects_disjoint(slot, layout.prev_paint));
    CHECK(rects_disjoint(slot, layout.next_paint));
    CHECK(rects_disjoint(slot, layout.separator));
  }
  for (std::size_t i = 0; i < layout.slots.size(); ++i) {
    if (layout.slots[i].empty())
      continue;
    for (std::size_t j = i + 1; j < layout.slots.size(); ++j)
      if (!layout.slots[j].empty())
        CHECK(rects_disjoint(layout.slots[i], layout.slots[j]));
  }
  CHECK(rects_disjoint(layout.prev, layout.next));
  CHECK(rects_disjoint(layout.prev, layout.gear));
  CHECK(rects_disjoint(layout.next, layout.gear));
  CHECK(rects_disjoint(layout.separator, layout.prev));
  CHECK(rects_disjoint(layout.separator, layout.next));
  CHECK(rects_disjoint(layout.separator, layout.gear));
  for (const auto &rect : {layout.prev, layout.next, layout.gear, layout.prev_paint,
                           layout.next_paint, layout.separator})
    CHECK(rect_inside_panel(layout, rect));
}

fusion::tsf::LayoutMetrics synthetic_metrics(bool allow_settings) {
  auto metrics = layout_metrics_for(20, 96);
  metrics.allow_settings = allow_settings;
  return metrics;
}

const auto synthetic_measure = [](const std::string &text) {
  return 10 * static_cast<int>(text.size());
};

fusion::CandidateEntry long_entry(int index) {
  fusion::CandidateEntry entry;
  entry.label = std::to_string(index + 1) + ". ";
  entry.text.clear();
  for (int i = 0; i < 20; ++i)
    entry.text += "很长的候选文本";
  entry.comment = "a long comment";
  return entry;
}

// D4: geometry coverage across narrow widths, long candidates, first_row > 0 with and
// without paging, scroll without paging, gear on/off and pairwise-disjoint targets.
void check_geometry_coverage() {
  using namespace fusion;
  using namespace fusion::tsf;
  const auto measure = synthetic_measure;
  for (int width : {200, 320, 800}) {
    for (bool gear : {false, true}) {
      const auto metrics = synthetic_metrics(gear);
      LayoutLimits limits;
      limits.max_width = width;
      limits.max_height = 600;

      // Scroll without paging, many long candidates.
      {
        CandidatePage page;
        page.arrangement = CandidateArrangement::Scroll;
        page.layout = CandidateLayout::Horizontal;
        page.page_size = 5;
        page.has_prev = false;
        page.has_next = false;
        page.cursor_index = 8;
        for (int i = 0; i < 15; ++i)
          page.entries.push_back(long_entry(i));
        const auto layout = layout_candidate_panel(page, measure, metrics, limits);
        check_layout_geometry(layout, width, 600);
        CHECK(layout.first_row >= 0);
        CHECK(layout.visible_rows >= 1);
        CHECK(gear ? !layout.gear.empty() : layout.gear.empty());
      }

      // Vertical with paging and first_row > 0.
      {
        CandidatePage page;
        page.layout = CandidateLayout::Vertical;
        page.has_prev = true;
        page.has_next = true;
        page.cursor_index = 14;
        for (int i = 0; i < 15; ++i) {
          CandidateEntry entry;
          entry.label = std::to_string(i + 1) + ". ";
          entry.text = "候" + std::to_string(i);
          page.entries.push_back(entry);
        }
        limits.max_height = 140;
        const auto layout = layout_candidate_panel(page, measure, metrics, limits);
        CHECK(layout.first_row > 0);
        CHECK(layout.visible_rows >= 1);
        check_layout_geometry(layout, width, 140);
        for (const auto &slot : layout.slots)
          if (!slot.empty())
            CHECK(!layout.gear.empty() || !layout.prev.empty() || !layout.next.empty() ||
                  layout.gear.empty());
        CHECK(layout.gear.bottom <= layout.slots[static_cast<std::size_t>(layout.first_row)].top);
        limits.max_height = 600;
      }

      // Vertical without paging and first_row > 0 (inline gear).
      {
        CandidatePage page;
        page.layout = CandidateLayout::Vertical;
        page.has_prev = false;
        page.has_next = false;
        page.cursor_index = 14;
        for (int i = 0; i < 15; ++i) {
          CandidateEntry entry;
          entry.label = std::to_string(i + 1) + ". ";
          entry.text = "候" + std::to_string(i);
          page.entries.push_back(entry);
        }
        limits.max_height = 120;
        const auto layout = layout_candidate_panel(page, measure, metrics, limits);
        CHECK(layout.first_row > 0);
        CHECK(gear ? !layout.gear.empty() : layout.gear.empty());
        const std::size_t first_visible = static_cast<std::size_t>(layout.first_row);
        CHECK(layout.gear.top == layout.slots[first_visible].top ||
              layout.gear.empty());
        check_layout_geometry(layout, width, 120);
        limits.max_height = 600;
      }

      // Horizontal with many long candidates.
      {
        CandidatePage page;
        page.layout = CandidateLayout::Horizontal;
        page.has_prev = true;
        page.has_next = true;
        page.cursor_index = 0;
        for (int i = 0; i < 10; ++i)
          page.entries.push_back(long_entry(i));
        const auto layout = layout_candidate_panel(page, measure, metrics, limits);
        check_layout_geometry(layout, width, 600);
        CHECK(gear ? !layout.gear.empty() : layout.gear.empty());
      }
    }
  }

  // A fitting candidate is never clipped, with or without the gear.
  for (bool gear : {false, true}) {
    const auto metrics = synthetic_metrics(gear);
    LayoutLimits limits;
    limits.max_width = 1920;
    limits.max_height = 1080;
    for (auto arrangement : {CandidateLayout::Horizontal, CandidateLayout::Vertical}) {
      CandidatePage page = candidate_window_layout::detail::make_page(arrangement, 5);
      page.cursor_index = 0;
      const auto layout = layout_candidate_panel(page, measure, metrics, limits);
      for (std::size_t index = 0; index < page.entries.size(); ++index)
        CHECK(!layout.slot_clipped(index));
      check_layout_geometry(layout, 1920, 1080);
    }
  }
}

// V3/V6 do not trade appearance for capacity: every arrangement keeps the same capacity,
// visible rows, first row and row count as the pre-fix metrics (the horizontal padding is the
// only height change and is dropped first when the work area is too short).
void check_capacity_unchanged() {
  using namespace fusion;
  using namespace fusion::tsf;
  const auto measure = synthetic_measure;
  auto make_layout_page = [](CandidateLayout layout, CandidateArrangement arrangement, bool pager) {
    CandidatePage page;
    page.layout = layout;
    page.arrangement = arrangement;
    page.page_size = 5;
    page.has_prev = pager;
    page.has_next = pager;
    page.cursor_index = 7;
    page.current_page = 1;
    page.window_first_page = 1;
    page.total_pages = 3;
    for (int i = 0; i < 10; ++i) {
      CandidateEntry entry;
      entry.label = std::to_string(i + 1) + ". ";
      entry.text = "候选" + std::to_string(i);
      entry.comment = "c" + std::to_string(i);
      page.entries.push_back(entry);
    }
    return page;
  };
  for (int dpi : {96, 144, 192}) {
    for (bool gear : {false, true}) {
      LayoutMetrics current = layout_metrics_for(20, dpi);
      current.allow_settings = gear;
      LayoutMetrics previous = current;
      previous.panel_padding = 0;
      previous.selection_inset = 0;
      previous.separator_inset = 0;
      for (int height : {120, 200, 600}) {
        LayoutLimits limits;
        limits.max_width = 800 * dpi / 96;
        limits.max_height = height * dpi / 96;
        for (bool pager : {false, true}) {
          const CandidatePage horizontal = make_layout_page(
              CandidateLayout::Horizontal, CandidateArrangement::Page, pager);
          const CandidatePage vertical = make_layout_page(
              CandidateLayout::Vertical, CandidateArrangement::Page, pager);
          const CandidatePage scroll = make_layout_page(
              CandidateLayout::Horizontal, CandidateArrangement::Scroll, pager);
          for (const CandidatePage *page : {&horizontal, &vertical, &scroll}) {
            const auto before = layout_candidate_panel(*page, measure, previous, limits);
            const auto after = layout_candidate_panel(*page, measure, current, limits);
            CHECK(before.row_capacity == after.row_capacity);
            CHECK(before.visible_rows == after.visible_rows);
            CHECK(before.first_row == after.first_row);
            CHECK(before.total_rows == after.total_rows);
            int before_shown = 0;
            int after_shown = 0;
            for (const auto &slot : before.slots)
              before_shown += slot.empty() ? 0 : 1;
            for (const auto &slot : after.slots)
              after_shown += slot.empty() ? 0 : 1;
            CHECK(before_shown == after_shown);
            const bool ordinary_horizontal =
                page->layout == CandidateLayout::Horizontal &&
                page->arrangement == CandidateArrangement::Page;
            if (ordinary_horizontal) {
              // With room to spare the padding is present; vertical and scroll keep their
              // exact height.
              CHECK(after.height ==
                    before.height + 2 * current.panel_padding);
            } else {
              CHECK(after.height == before.height);
            }
          }
        }
      }
    }
  }
  // The ordinary horizontal padding is dropped first when the work area is too short.
  {
    const LayoutMetrics metrics = layout_metrics_for(20, 96);
    LayoutMetrics current = metrics;
    current.panel_padding = 4;
    LayoutMetrics previous = current;
    previous.panel_padding = 0;
    CandidatePage page;
    page.layout = CandidateLayout::Horizontal;
    page.cursor_index = 0;
    CandidateEntry entry;
    entry.label = "1. ";
    entry.text = "候";
    page.entries.push_back(entry);
    const int base = layout_candidate_panel(page, measure, previous).height;
    LayoutLimits justTooShort;
    justTooShort.max_width = 800;
    justTooShort.max_height = base + 2 * current.panel_padding - 1;
    const auto dropped = layout_candidate_panel(page, measure, current, justTooShort);
    CHECK(dropped.height == base);
    LayoutLimits fits;
    fits.max_width = 800;
    fits.max_height = base + 2 * current.panel_padding;
    const auto kept = layout_candidate_panel(page, measure, current, fits);
    CHECK(kept.height == base + 2 * current.panel_padding);
  }
}

struct GlyphGroup {
  int left = 0;
  int right = 0;
  int top = 0;
  int bottom = 0;
};

std::vector<GlyphGroup> glyph_groups(const PixelSurface &surface, COLORREF background, int left,
                                     int right, int top, int bottom) {
  std::vector<GlyphGroup> groups;
  bool open = false;
  GlyphGroup current;
  for (int x = left; x < right; ++x) {
    int column_top = 1 << 30;
    int column_bottom = -1;
    for (int y = top; y < bottom; ++y) {
      if (color_distance(surface.pixel(x, y), background) > 60) {
        column_top = (std::min)(column_top, y);
        column_bottom = (std::max)(column_bottom, y);
      }
    }
    if (column_bottom >= 0) {
      if (!open) {
        current = GlyphGroup{x, x + 1, column_top, column_bottom};
        open = true;
      } else {
        current.right = x + 1;
        current.top = (std::min)(current.top, column_top);
        current.bottom = (std::max)(current.bottom, column_bottom);
      }
    } else if (open) {
      groups.push_back(current);
      open = false;
    }
  }
  if (open)
    groups.push_back(current);
  return groups;
}

// Rendered-pixel checks through the product drawing code for V1-V6.
void check_rendered_pixels() {
  using namespace fusion;
  using namespace fusion::tsf;
  for (int dpi : {96, 144}) {
    g_dpi = dpi;
    g_work = RECT{0, 0, 1920 * dpi / 96, 1080 * dpi / 96};
    for (int mode = 0; mode < 3; ++mode) {
      const bool dark = mode == 1;
      const bool hc = mode == 2;
      CandidateView view(read_test_cursor);
      configure_pixel_view(view, dark, hc);
      CHECK(view.ensure_created(nullptr, nullptr, 0, nullptr, false));
      auto page = candidate_window_layout::detail::make_page(CandidateLayout::Horizontal, 5);
      page.cursor_index = 0;
      view.show(page, POINT{40, 40});
      const auto &layout = view.layout();
      const auto palette = view.palette();
      const auto metrics = layout_metrics_for(view.line_height(), view.dpi());
      PixelSurface surface;
      CHECK(capture_panel(view, surface));

      // V1/V2: the gear has a transparent centre (background colour), an icon-coloured
      // ring, and antialiased coverage between the two.
      CHECK(!layout.gear.empty());
      if (!layout.gear.empty()) {
        const int cx = (layout.gear.left + layout.gear.right) / 2;
        const int cy = (layout.gear.top + layout.gear.bottom) / 2;
        CHECK(surface.pixel(cx, cy) == palette.background);
        const int offset =
            static_cast<int>(std::lround(3.4 * static_cast<double>(dpi) / 96.0));
        CHECK(surface.pixel(cx + offset, cy) == palette.icon);
        bool saw_blend = false;
        for (int y = layout.gear.top; y < layout.gear.bottom && !saw_blend; ++y) {
          for (int x = layout.gear.left; x < layout.gear.right; ++x) {
            const COLORREF pixel = surface.pixel(x, y);
            if (pixel != palette.background && pixel != palette.icon) {
              saw_blend = true;
              break;
            }
          }
        }
        CHECK(saw_blend);
      }

      // V3: the top and bottom border pixels beside the selected first candidate keep the
      // border colour in the ordinary horizontal arrangement.
      const int border_x = (layout.slots[0].left + layout.slots[0].right) / 2;
      CHECK(surface.pixel(border_x, 0) == palette.border);
      CHECK(surface.pixel(border_x, layout.height - 1) == palette.border);

      // V3: the same border protection for vertical without paging, whose first row starts
      // at the top of the panel.
      auto vertical = candidate_window_layout::detail::make_page(CandidateLayout::Vertical, 5);
      vertical.has_prev = false;
      vertical.has_next = false;
      vertical.cursor_index = 0;
      view.show(vertical, POINT{40, 40});
      PixelSurface vertical_surface;
      CHECK(capture_panel(view, vertical_surface));
      const auto &vertical_layout = view.layout();
      const int vertical_border_x =
          (vertical_layout.slots[0].left + vertical_layout.slots[0].right) / 2;
      CHECK(vertical_surface.pixel(vertical_border_x, 0) == palette.border);
      CHECK(vertical_surface.pixel(vertical_border_x, vertical_layout.height - 1) ==
            palette.border);

      // V5: index and body baselines are equal in the panel.
      CandidatePage baseline_page;
      baseline_page.layout = CandidateLayout::Horizontal;
      baseline_page.cursor_index = -1;
      CandidateEntry baseline_entry;
      baseline_entry.label = "1. ";
      baseline_entry.text = "1";
      baseline_page.entries.push_back(baseline_entry);
      view.show(baseline_page, POINT{40, 40});
      PixelSurface baseline_surface;
      CHECK(capture_panel(view, baseline_surface));
      {
        const auto &slot = view.layout().slots[0];
        const LayoutRect text_cell = view.layout().text_rect(0);
        const auto groups =
            glyph_groups(baseline_surface, palette.background, text_cell.left, text_cell.right,
                         slot.top, slot.bottom);
        CHECK(groups.size() >= 2);
        if (groups.size() >= 2)
          CHECK(groups[0].bottom == groups[1].bottom);
      }

      // V5: the full-text box shares the same baseline rule.
      {
        CandidatePage detail_page;
        detail_page.layout = CandidateLayout::Horizontal;
        detail_page.cursor_index = 0;
        CandidateEntry entry;
        entry.label = "1. ";
        entry.text = "1 ";
        for (int i = 0; i < 20; ++i)
          entry.text += "很";
        detail_page.entries.push_back(entry);
        view.show(detail_page, POINT{40, 40});
        CHECK(view.tip_window() != nullptr && IsWindowVisible(view.tip_window()));
        if (view.tip_window() != nullptr) {
          RECT tip_rect{};
          GetClientRect(view.tip_window(), &tip_rect);
          PixelSurface tip_surface;
          CHECK(tip_surface.create(static_cast<int>(tip_rect.right),
                                   static_cast<int>(tip_rect.bottom)));
          view.paint_tip_surface(tip_surface.dc, tip_surface.width, tip_surface.height);
          const int padding = 6 * dpi / 96;
          const auto groups = glyph_groups(
              tip_surface, palette.background, padding, tip_surface.width - padding, padding,
              tip_surface.height - padding);
          CHECK(groups.size() >= 2);
          if (groups.size() >= 2)
            CHECK(groups[0].bottom == groups[1].bottom);
        }
      }

      // V4: hidden-row bars span the whole candidate area and leave the selection intact.
      for (bool hidden_above : {false, true}) {
        g_work = RECT{0, 0, 1920 * dpi / 96, 65 * dpi / 96};
        CandidatePage scroll =
            candidate_window_layout::detail::make_page(CandidateLayout::Horizontal, 10);
        scroll.arrangement = CandidateArrangement::Scroll;
        scroll.page_size = 5;
        scroll.has_prev = true;
        scroll.has_next = true;
        scroll.current_page = hidden_above ? 1 : 0;
        scroll.window_first_page = 0;
        scroll.total_pages = 3;
        scroll.cursor_index = hidden_above ? 9 : 4;
        view.show(scroll, POINT{40, 40});
        const auto &scroll_layout = view.layout();
        CHECK(scroll_layout.total_rows > scroll_layout.visible_rows);
        CHECK(scroll_layout.rows_hidden_above() == hidden_above);
        PixelSurface scroll_surface;
        CHECK(capture_panel(view, scroll_surface));
        int left = 0;
        int right = 0;
        int first_top = 0;
        int last_bottom = 0;
        bool any = false;
        for (const auto &slot : scroll_layout.slots) {
          if (slot.empty())
            continue;
          if (!any) {
            any = true;
            left = slot.left;
            right = slot.right;
            first_top = slot.top;
            last_bottom = slot.bottom;
          } else {
            left = (std::min)(left, slot.left);
            right = (std::max)(right, slot.right);
            first_top = (std::min)(first_top, slot.top);
            last_bottom = (std::max)(last_bottom, slot.bottom);
          }
        }
        CHECK(any);
        if (any) {
          const auto &selected = scroll_layout.slots[static_cast<std::size_t>(
              hidden_above ? 9 : 4)];
          CHECK(!selected.empty());
          if (hidden_above) {
            const int bar_y = first_top;
            bool spans = true;
            for (int x = left; x < right; ++x)
              spans = spans && scroll_surface.pixel(x, bar_y) == palette.indicator;
            CHECK(spans);
            const int selection_x = (selected.left + selected.right) / 2;
            CHECK(scroll_surface.pixel(selection_x, first_top + metrics.selection_inset + 1) ==
                  palette.selection);
          } else {
            const int bar_y = last_bottom - 1;
            bool spans = true;
            for (int x = left; x < right; ++x)
              spans = spans && scroll_surface.pixel(x, bar_y) == palette.indicator;
            CHECK(spans);
            const int selection_x = (selected.left + selected.right) / 2;
            CHECK(scroll_surface.pixel(
                      selection_x, last_bottom - metrics.selection_inset - 1) ==
                  palette.selection);
          }
        }
      }
      g_work = RECT{0, 0, 1920 * dpi / 96, 1080 * dpi / 96};
      view.destroy();
    }
  }
}

// W1: the corner-tile selection mask (mirrored corners plus solid rectangles) must equal
// the full rounded-rectangle mask pixel for pixel for several widths and both DPIs.
void check_selection_mask_equivalence() {
  using namespace fusion;
  using namespace fusion::tsf;
  const auto blend_reference = [](COLORREF foreground, COLORREF background, int alpha) {
    if (alpha >= 255)
      return foreground;
    if (alpha <= 0)
      return background;
    const auto mix = [alpha](int top, int bottom) {
      return (top * alpha + bottom * (255 - alpha) + 127) / 255;
    };
    return RGB(mix(GetRValue(foreground), GetRValue(background)),
               mix(GetGValue(foreground), GetGValue(background)),
               mix(GetBValue(foreground), GetBValue(background)));
  };
  for (int dpi : {96, 144}) {
    g_dpi = dpi;
    g_work = RECT{0, 0, 1920 * dpi / 96, 1080 * dpi / 96};
    for (int mode = 0; mode < 3; ++mode) {
      const bool dark = mode == 1;
      const bool hc = mode == 2;
      CandidateView view(read_test_cursor);
      configure_pixel_view(view, dark, hc);
      view.set_tray_bridge(CandidateView::no_tray_bridge());
      CHECK(view.ensure_created(nullptr, nullptr, 0, nullptr, false));
      for (int spaces : {0, 20, 60, 140}) {
        CandidatePage page;
        page.layout = CandidateLayout::Vertical;
        // Pager controls live in the band above the row, so the selected block spans the full
        // row width and no control or ellipsis ink overlaps it.
        page.has_prev = true;
        page.has_next = true;
        page.cursor_index = 0;
        CandidateEntry entry;
        entry.text.assign(static_cast<std::size_t>(spaces), ' ');
        page.entries.push_back(entry);
        view.show(page, POINT{40, 40});
        const auto &layout = view.layout();
        const auto palette = view.palette();
        const auto metrics = layout_metrics_for(view.line_height(), view.dpi());
        const LayoutRect slot = layout.slots[0];
        CHECK(!slot.empty());
        if (slot.empty())
          continue;
        const LayoutRect block{slot.left, slot.top + metrics.selection_inset, slot.right,
                               slot.bottom - metrics.selection_inset};
        PixelSurface surface;
        CHECK(capture_panel(view, surface));
        candidate_view_detail::ShapeMaskSpec spec;
        spec.kind = candidate_view_detail::ShapeMaskKind::RoundedRect;
        spec.width = block.right - block.left;
        spec.height = block.bottom - block.top;
        spec.radius = metrics.selection_radius;
        const auto mask = candidate_view_detail::rasterize_shape_mask(spec);
        int mismatches = 0;
        for (int y = block.top; y < block.bottom; ++y) {
          for (int x = block.left; x < block.right; ++x) {
            const int alpha =
                mask.coverage[static_cast<std::size_t>(y - block.top) *
                                  static_cast<std::size_t>(mask.width) +
                              static_cast<std::size_t>(x - block.left)];
            const COLORREF want =
                blend_reference(palette.selection, palette.background, alpha);
            if (surface.pixel(x, y) != want)
              ++mismatches;
          }
        }
        CHECK(mismatches == 0);
      }
      view.destroy();
    }
  }
}

// W2/W4: every pixel of the one-pixel panel outline outside the rounded corners is the
// border colour for all arrangements, pager and gear states, appearance modes and 100%/150%.
// The corner arc is also checked against the 8-DIP window radius (not 10).
void check_panel_outline() {
  using namespace fusion;
  using namespace fusion::tsf;
  const CandidateLayout layouts[] = {CandidateLayout::Horizontal, CandidateLayout::Vertical,
                                     CandidateLayout::Horizontal};
  const CandidateArrangement arrangements[] = {CandidateArrangement::Page,
                                               CandidateArrangement::Page,
                                               CandidateArrangement::Scroll};
  for (int dpi : {96, 144}) {
    g_dpi = dpi;
    g_work = RECT{0, 0, 1920 * dpi / 96, 1080 * dpi / 96};
    for (int mode = 0; mode < 3; ++mode) {
      const bool dark = mode == 1;
      const bool hc = mode == 2;
      for (bool gear : {false, true}) {
        CandidateView view(read_test_cursor);
        configure_pixel_view(view, dark, hc);
        if (gear)
          view.set_tray_bridge(CandidateView::TrayBridge{always_available_tray, nullptr,
                                                         nullptr});
        else
          view.set_tray_bridge(CandidateView::no_tray_bridge());
        CHECK(view.ensure_created(nullptr, nullptr, 0, nullptr, false));
        for (int arrangement = 0; arrangement < 3; ++arrangement) {
          for (bool pager : {false, true}) {
            auto page = candidate_window_layout::detail::make_page(layouts[arrangement], 5);
            page.arrangement = arrangements[arrangement];
            page.has_prev = pager;
            page.has_next = pager;
            page.cursor_index = 0;
            if (arrangements[arrangement] == CandidateArrangement::Scroll) {
              page.page_size = 5;
              page.current_page = 0;
              page.window_first_page = 0;
              page.total_pages = 3;
            }
            view.show(page, POINT{40, 40});
            const auto &layout = view.layout();
            const auto palette = view.palette();
            const auto metrics = layout_metrics_for(view.line_height(), view.dpi());
            CHECK(layout.gear.empty() != gear);
            const int expected_radius = (std::max)(4, 8 * dpi / 96);
            CHECK(metrics.corner_radius == expected_radius);
            PixelSurface surface;
            CHECK(capture_panel(view, surface));
            const int radius = metrics.corner_radius;
            const int w = layout.width;
            const int h = layout.height;
            int bad = 0;
            for (int x = radius; x < w - radius; ++x) {
              if (surface.pixel(x, 0) != palette.border)
                ++bad;
              if (surface.pixel(x, h - 1) != palette.border)
                ++bad;
            }
            for (int y = radius; y < h - radius; ++y) {
              if (surface.pixel(0, y) != palette.border)
                ++bad;
              if (surface.pixel(w - 1, y) != palette.border)
                ++bad;
            }
            CHECK(bad == 0);
            // Reference outline at the 8-DIP window radius: every border pixel in the corner
            // squares must be the border colour in the rendered panel as well.
            PixelSurface reference;
            CHECK(reference.create(w, h));
            if (reference.bits != nullptr) {
              RECT full{0, 0, w, h};
              HBRUSH fill = CreateSolidBrush(palette.background);
              FillRect(reference.dc, &full, fill);
              DeleteObject(fill);
              HPEN pen = CreatePen(PS_SOLID, 1, palette.border);
              HGDIOBJ old_brush = SelectObject(reference.dc, GetStockObject(NULL_BRUSH));
              HGDIOBJ old_pen = SelectObject(reference.dc, pen);
              if (palette.rounded && view.rounded_applied())
                RoundRect(reference.dc, 0, 0, w, h, expected_radius * 2, expected_radius * 2);
              else
                Rectangle(reference.dc, 0, 0, w, h);
              SelectObject(reference.dc, old_pen);
              SelectObject(reference.dc, old_brush);
              DeleteObject(pen);
              int arc_mismatches = 0;
              for (int cy = 0; cy < 2; ++cy) {
                for (int cx = 0; cx < 2; ++cx) {
                  for (int y = 0; y < radius; ++y) {
                    for (int x = 0; x < radius; ++x) {
                      const int px = cx ? w - 1 - x : x;
                      const int py = cy ? h - 1 - y : y;
                      if (reference.pixel(px, py) == palette.border &&
                          surface.pixel(px, py) != palette.border)
                        ++arc_mismatches;
                    }
                  }
                }
              }
              CHECK(arc_mismatches == 0);
            }
          }
        }
        view.destroy();
      }
    }
  }
}

// W3: the full-text box fills its whole rectangle before drawing, so every corner pixel
// outside the rounded arc is the panel background even when the target starts otherwise.
void check_tip_corners() {
  using namespace fusion;
  using namespace fusion::tsf;
  for (int dpi : {96, 144}) {
    g_dpi = dpi;
    g_work = RECT{0, 0, 1920 * dpi / 96, 1080 * dpi / 96};
    for (int mode = 0; mode < 3; ++mode) {
      const bool dark = mode == 1;
      const bool hc = mode == 2;
      CandidateView view(read_test_cursor);
      configure_pixel_view(view, dark, hc);
      CHECK(view.ensure_created(nullptr, nullptr, 0, nullptr, false));
      CandidatePage page;
      page.layout = CandidateLayout::Horizontal;
      page.cursor_index = 0;
      CandidateEntry entry;
      entry.label = "1. ";
      entry.text = "1 ";
      for (int i = 0; i < 20; ++i)
        entry.text += "很";
      page.entries.push_back(entry);
      view.show(page, POINT{40, 40});
      CHECK(view.tip_window() != nullptr && IsWindowVisible(view.tip_window()));
      if (view.tip_window() != nullptr) {
        RECT tip_rect{};
        GetClientRect(view.tip_window(), &tip_rect);
        const int w = static_cast<int>(tip_rect.right);
        const int h = static_cast<int>(tip_rect.bottom);
        PixelSurface surface;
        CHECK(surface.create(w, h));
        surface.prefill(RGB(255, 0, 255));
        view.paint_tip_surface(surface.dc, w, h);
        const auto palette = view.palette();
        const auto metrics = layout_metrics_for(view.line_height(), view.dpi());
        const int radius = metrics.corner_radius;
        const bool rounded = palette.rounded && view.tip_rounded_applied();
        const COLORREF corner_expected = rounded ? palette.background : palette.border;
        CHECK(surface.pixel(0, 0) == corner_expected);
        CHECK(surface.pixel(w - 1, 0) == corner_expected);
        CHECK(surface.pixel(0, h - 1) == corner_expected);
        CHECK(surface.pixel(w - 1, h - 1) == corner_expected);
        int leftover = 0;
        for (int cy = 0; cy < 2; ++cy) {
          for (int cx = 0; cx < 2; ++cx) {
            for (int y = 0; y < radius; ++y) {
              for (int x = 0; x < radius; ++x) {
                const int px = cx ? w - 1 - x : x;
                const int py = cy ? h - 1 - y : y;
                const COLORREF pixel = surface.pixel(px, py);
                if (pixel != palette.background && pixel != palette.border)
                  ++leftover;
              }
            }
          }
        }
        CHECK(leftover == 0);
      }
      view.destroy();
    }
  }
}

} // namespace

int main() {
  fusion::tsf::CandidateView::set_default_tray_bridge(fusion::tsf::CandidateView::no_tray_bridge());
  // 1. display_index (X2): decimal digits + one ASCII dot + optional trailing ASCII spaces
  //    are displayed as the digits alone; all other labels stay byte for byte. Projection is
  //    never mutated, and the layout's own gap is the only space.
  CHECK(fusion::tsf::display_index("1.") == "1");
  CHECK(fusion::tsf::display_index("1. ") == "1");
  CHECK(fusion::tsf::display_index("10. ") == "10");
  CHECK(fusion::tsf::display_index("1.  ") == "1");
  CHECK(fusion::tsf::display_index("10.") == "10");
  CHECK(fusion::tsf::display_index("1") == "1");
  CHECK(fusion::tsf::display_index("") == "");
  CHECK(fusion::tsf::display_index(".") == ".");
  CHECK(fusion::tsf::display_index(". ") == ". ");
  CHECK(fusion::tsf::display_index(".  ") == ".  ");
  CHECK(fusion::tsf::display_index("a.") == "a.");
  CHECK(fusion::tsf::display_index("a. ") == "a. ");
  CHECK(fusion::tsf::display_index("1..") == "1..");
  CHECK(fusion::tsf::display_index("1.. ") == "1.. ");
  CHECK(fusion::tsf::display_index("1.2.") == "1.2.");
  CHECK(fusion::tsf::display_index("1.2. ") == "1.2. ");
  CHECK(fusion::tsf::display_index("1. a") == "1. a");
  CHECK(fusion::tsf::display_index("1.\t") == "1.\t");
  CHECK(fusion::tsf::display_index("1.\xC2\xA0") == "1.\xC2\xA0"); // non-breaking space
  CHECK(fusion::tsf::display_index("①. ") == "①. ");
  {
    fusion::CandidateEntry entry;
    entry.label = "10. ";
    entry.text = "你好";
    const auto runs = fusion::tsf::slot_display_runs(
        entry, fusion::tsf::LayoutMeasure{
                   [](const std::string &s) { return static_cast<int>(s.size()) * 10; },
                   [](const std::string &s) { return static_cast<int>(s.size()) * 6; }, 4});
    CHECK(runs.index == "10");
    CHECK(runs.gap_width == 4);
    CHECK(runs.natural() == runs.index_width + 4 + runs.body_width);
    CHECK(entry.label == "10. "); // projection entry untouched
  }

  // 1b. The palette builder is pure: theme, accent, High Contrast pairs, missing values and
  //     Windows 10/11 fallback are tested from injected values, never by changing the machine.
  {
    using fusion::tsf::SystemAppearance;
    using fusion::tsf::build_candidate_palette;
    using fusion::tsf::text_color_for;
    using fusion::tsf::contrasting_text_on;
    SystemAppearance light;
    light.theme_known = true;
    light.light_theme = true;
    light.accent_known = true;
    light.accent = RGB(0x00, 0x67, 0xC0);
    light.windows_11 = true;
    const auto lp = build_candidate_palette(light);
    CHECK(!lp.dark && !lp.high_contrast && lp.rounded && lp.shadow);
    CHECK(lp.background == RGB(0xFB, 0xFB, 0xFB));
    CHECK(lp.text == RGB(0x1A, 0x1A, 0x1A));
    CHECK(lp.index == RGB(0x8A, 0x8A, 0x8A));
    CHECK(lp.border == fusion::tsf::blend_color(lp.background, RGB(0, 0, 0), 20));
    CHECK(lp.selection == light.accent);
    CHECK(lp.on_selection == contrasting_text_on(light.accent));
    CHECK(text_color_for(lp, fusion::tsf::TextRole::Body, false) == lp.text);
    CHECK(text_color_for(lp, fusion::tsf::TextRole::Index, false) == lp.index);
    CHECK(text_color_for(lp, fusion::tsf::TextRole::Comment, false) == lp.comment);
    for (auto role : {fusion::tsf::TextRole::Body, fusion::tsf::TextRole::Index,
                      fusion::tsf::TextRole::Comment})
      CHECK(text_color_for(lp, role, true) == lp.on_selection);

    SystemAppearance dark;
    dark.theme_known = true;
    dark.light_theme = false;
    dark.accent_known = true;
    dark.accent = RGB(0x4C, 0xC2, 0xFF);
    dark.windows_11 = true;
    const auto dp = build_candidate_palette(dark);
    CHECK(dp.dark && dp.rounded && dp.shadow && !dp.high_contrast);
    CHECK(dp.background == RGB(0x2C, 0x2C, 0x2C));
    CHECK(dp.text == RGB(0xF2, 0xF2, 0xF2));
    CHECK(dp.index == RGB(0x9E, 0x9E, 0x9E));
    CHECK(dp.border == fusion::tsf::blend_color(dp.background, RGB(255, 255, 255), 20));
    CHECK(dp.selection == dark.accent);
    CHECK(dp.on_selection == contrasting_text_on(dark.accent));

    // Missing or inaccessible theme/accent data stays at the documented fallback: light
    // theme and the system selection pair.
    SystemAppearance missing;
    missing.highlight = RGB(0x11, 0x22, 0x33);
    missing.highlight_text = RGB(0xEE, 0xDD, 0xCC);
    const auto mp = build_candidate_palette(missing);
    CHECK(!mp.dark && !mp.rounded && mp.shadow);
    CHECK(mp.selection == missing.highlight);
    CHECK(mp.on_selection == missing.highlight_text);

    // Windows 10 keeps the shadow and uses square outer corners.
    SystemAppearance win10 = light;
    win10.windows_11 = false;
    const auto w10 = build_candidate_palette(win10);
    CHECK(!w10.rounded && w10.shadow && !w10.high_contrast);

    // Custom High Contrast pairs: system colours only, no decorative rounding or shadow.
    SystemAppearance hc_dark;
    hc_dark.high_contrast = true;
    hc_dark.window = RGB(0x00, 0x00, 0x00);
    hc_dark.window_text = RGB(0xFF, 0xFF, 0xFF);
    hc_dark.highlight = RGB(0xFF, 0xFF, 0x00);
    hc_dark.highlight_text = RGB(0x00, 0x00, 0x00);
    hc_dark.gray_text = RGB(0x80, 0x80, 0x80);
    hc_dark.scrollbar = RGB(0x20, 0x20, 0x20);
    hc_dark.windows_11 = true;
    const auto hc1 = build_candidate_palette(hc_dark);
    CHECK(hc1.high_contrast && !hc1.rounded && !hc1.shadow);
    CHECK(hc1.background == hc_dark.window);
    CHECK(hc1.border == hc_dark.window_text);
    CHECK(hc1.text == hc_dark.window_text);
    CHECK(hc1.index == hc_dark.window_text && hc1.comment == hc_dark.window_text);
    CHECK(hc1.selection == hc_dark.highlight);
    CHECK(hc1.on_selection == hc_dark.highlight_text);
    CHECK(hc1.disabled == hc_dark.gray_text);
    CHECK(hc1.scroll_track == hc_dark.scrollbar);
    CHECK(hc1.scroll_thumb == hc_dark.window_text);

    SystemAppearance hc_light = hc_dark;
    hc_light.window = RGB(0xFF, 0xFF, 0xFF);
    hc_light.window_text = RGB(0x00, 0x00, 0x00);
    hc_light.highlight = RGB(0x00, 0x00, 0xFF);
    hc_light.highlight_text = RGB(0xFF, 0xFF, 0xFF);
    const auto hc2 = build_candidate_palette(hc_light);
    CHECK(hc2.high_contrast && !hc2.rounded && !hc2.shadow);
    CHECK(hc2.background == hc_light.window && hc2.text == hc_light.window_text);
    CHECK(hc2.selection == hc_light.highlight && hc2.on_selection == hc_light.highlight_text);
  }

  // 1c. X1: the selected candidate uses the Windows 11 accent-fill shades from the raw
  //     AccentPalette (Dark1 on the light panel, Light2 on the dark panel), with white/black
  //     text by panel and WCAG contrast >= 4.5. The pure builder decides everything.
  {
    using fusion::tsf::TextRole;
    using fusion::tsf::SystemAppearance;
    using fusion::tsf::build_candidate_palette;
    using fusion::tsf::contrast_ratio;
    using fusion::tsf::parse_accent_palette;
    using fusion::tsf::text_color_for;

    struct Case {
      const char *name;
      COLORREF base;
      COLORREF light2;
      COLORREF dark1;
    };
    const auto make_palette = [](COLORREF base, COLORREF light2, COLORREF dark1) {
      std::array<BYTE, 32> bytes{};
      const auto put = [&bytes](std::size_t index, COLORREF color) {
        bytes[index * 4 + 0] = GetRValue(color);
        bytes[index * 4 + 1] = GetGValue(color);
        bytes[index * 4 + 2] = GetBValue(color);
        bytes[index * 4 + 3] = 0;
      };
      put(0, base);  // Light3
      put(1, light2); // Light2
      put(2, base);  // Light1
      put(3, base);  // base
      put(4, dark1); // Dark1
      put(5, dark1); // Dark2
      put(6, dark1); // Dark3
      put(7, RGB(255, 0, 0)); // complement, unused
      return bytes;
    };
    const auto expected_text = [](COLORREF block, bool dark) {
      const COLORREF preferred = dark ? RGB(0, 0, 0) : RGB(255, 255, 255);
      const COLORREF other = dark ? RGB(255, 255, 255) : RGB(0, 0, 0);
      return contrast_ratio(block, preferred) >= 4.5 ? preferred : other;
    };
    const auto check_themes = [&](const Case &c, COLORREF expected_light,
                                  COLORREF expected_dark) {
      const auto bytes = make_palette(c.base, c.light2, c.dark1);
      for (bool dark : {false, true}) {
        SystemAppearance appearance;
        appearance.theme_known = true;
        appearance.light_theme = !dark;
        appearance.windows_11 = true;
        appearance.accent_known = true;
        appearance.accent = c.base; // DWM accent alone would give a different block
        CHECK(parse_accent_palette(REG_BINARY, bytes.data(),
                                   static_cast<DWORD>(bytes.size()), appearance));
        CHECK(appearance.accent_palette_known);
        CHECK(appearance.accent_light2 == c.light2 && appearance.accent_dark1 == c.dark1);
        const auto palette = build_candidate_palette(appearance);
        const COLORREF expected = dark ? expected_dark : expected_light;
        CHECK(palette.dark == dark);
        CHECK(palette.selection == expected);
        CHECK(palette.on_selection == expected_text(expected, dark));
        CHECK(contrast_ratio(palette.selection, palette.on_selection) >= 4.5);
        for (auto role : {TextRole::Body, TextRole::Index, TextRole::Comment})
          CHECK(text_color_for(palette, role, true) == palette.on_selection);
      }
    };

    // Default blue: Light2 #4CC2FF, Dark1 #0067C0. The light block is #0067C0 with white
    // text (the old #0078D4 block chose black); the dark block is #4CC2FF with black text.
    const Case blue{"default blue", RGB(0x00, 0x78, 0xD4), RGB(0x4C, 0xC2, 0xFF),
                    RGB(0x00, 0x67, 0xC0)};
    check_themes(blue, RGB(0x00, 0x67, 0xC0), RGB(0x4C, 0xC2, 0xFF));
    {
      const auto bytes = make_palette(blue.base, blue.light2, blue.dark1);
      SystemAppearance light;
      light.theme_known = true;
      light.light_theme = true;
      light.windows_11 = true;
      light.accent_known = true;
      light.accent = RGB(0x00, 0x78, 0xD4);
      CHECK(parse_accent_palette(REG_BINARY, bytes.data(), 32, light));
      const auto lp = build_candidate_palette(light);
      CHECK(lp.selection == RGB(0x00, 0x67, 0xC0));
      CHECK(lp.on_selection == RGB(255, 255, 255));
      SystemAppearance dark = light;
      dark.light_theme = false;
      const auto dp = build_candidate_palette(dark);
      CHECK(dp.selection == RGB(0x4C, 0xC2, 0xFF));
      CHECK(dp.on_selection == RGB(0, 0, 0));
    }
    check_themes(Case{"yellow", RGB(0xFF, 0xB9, 0x00), RGB(0xFF, 0xE6, 0x6D),
                      RGB(0xC6, 0x8A, 0x00)},
                 RGB(0xC6, 0x8A, 0x00), RGB(0xFF, 0xE6, 0x6D));
    check_themes(Case{"black", RGB(0, 0, 0), RGB(0, 0, 0), RGB(0, 0, 0)}, RGB(0, 0, 0),
                 RGB(0, 0, 0));
    check_themes(Case{"white", RGB(255, 255, 255), RGB(255, 255, 255), RGB(255, 255, 255)},
                 RGB(255, 255, 255), RGB(255, 255, 255));
    check_themes(Case{"grey", RGB(0x76, 0x76, 0x76), RGB(0x9E, 0x9E, 0x9E),
                      RGB(0x55, 0x55, 0x55)},
                 RGB(0x55, 0x55, 0x55), RGB(0x9E, 0x9E, 0x9E));

    // Missing palette falls back to the DWM accent itself, including a valid black accent.
    for (bool dark : {false, true}) {
      for (COLORREF accent : {RGB(0x00, 0x78, 0xD4), RGB(0, 0, 0), RGB(0xFF, 0xFF, 0xFF)}) {
        SystemAppearance appearance;
        appearance.theme_known = true;
        appearance.light_theme = !dark;
        appearance.windows_11 = true;
        appearance.accent_known = true;
        appearance.accent = accent;
        const auto palette = build_candidate_palette(appearance);
        CHECK(palette.selection == accent);
        CHECK(palette.on_selection == expected_text(accent, dark));
        CHECK(contrast_ratio(palette.selection, palette.on_selection) >= 4.5);
      }
    }

    // Wrong size and wrong type are rejected and leave the palette missing; the builder then
    // uses the accent, or the system selection pair when no accent is available either.
    {
      const auto bytes = make_palette(blue.base, blue.light2, blue.dark1);
      SystemAppearance appearance;
      appearance.theme_known = true;
      appearance.light_theme = true;
      appearance.windows_11 = true;
      appearance.accent_known = true;
      appearance.accent = RGB(0x12, 0x34, 0x56);
      appearance.highlight = RGB(0x11, 0x22, 0x33);
      appearance.highlight_text = RGB(0xEE, 0xDD, 0xCC);
      CHECK(!parse_accent_palette(REG_BINARY, bytes.data(), 31, appearance));
      CHECK(!parse_accent_palette(REG_BINARY, bytes.data(), 33, appearance));
      CHECK(!parse_accent_palette(REG_BINARY, bytes.data(), 0, appearance));
      CHECK(!parse_accent_palette(REG_SZ, bytes.data(), 32, appearance));
      CHECK(!parse_accent_palette(REG_DWORD, bytes.data(), 32, appearance));
      CHECK(!parse_accent_palette(REG_BINARY, nullptr, 32, appearance));
      CHECK(!appearance.accent_palette_known);
      const auto fallback = build_candidate_palette(appearance);
      CHECK(fallback.selection == appearance.accent);
      CHECK(fallback.on_selection == expected_text(appearance.accent, false));

      appearance.accent_known = false;
      const auto system_pair = build_candidate_palette(appearance);
      CHECK(system_pair.selection == appearance.highlight);
      CHECK(system_pair.on_selection == appearance.highlight_text);
    }
  }

  // 2. WCAG contrast on every accent, including the black/white crossover.
  CHECK(std::abs(fusion::tsf::contrast_ratio(RGB(0, 0, 0), RGB(255, 255, 255)) - 21.0) < 0.001);
  const COLORREF accents[] = {
      RGB(0, 0, 0), RGB(255, 255, 255), RGB(0, 0x67, 0xC0), RGB(0x4C, 0xC2, 0xFF),
      RGB(255, 0, 0), RGB(0, 255, 0), RGB(0, 0, 255), RGB(255, 255, 0),
      RGB(0x76, 0x76, 0x76), RGB(0x77, 0x77, 0x77), RGB(0x78, 0x78, 0x78),
      RGB(0x80, 0x80, 0x80),
  };
  bool saw_black = false;
  bool saw_white = false;
  for (COLORREF accent : accents) {
    const COLORREF on = fusion::tsf::contrasting_text_on(accent);
    CHECK(on == RGB(0, 0, 0) || on == RGB(255, 255, 255));
    CHECK(fusion::tsf::contrast_ratio(accent, on) >= 4.5);
    saw_black = saw_black || on == RGB(0, 0, 0);
    saw_white = saw_white || on == RGB(255, 255, 255);
  }
  CHECK(saw_black && saw_white);

  // 3. One palette shared by both surfaces, with an 8% blended border and accessible text.
  const CandidatePalette palette = fusion::tsf::resolve_candidate_palette();
  CHECK(palette.background != palette.text);
  CHECK(palette.background != palette.border);
  CHECK(fusion::tsf::contrast_ratio(palette.text, palette.background) >= 4.5);
  CHECK(fusion::tsf::contrast_ratio(palette.selection, palette.on_selection) >= 4.5);
  CHECK(palette.high_contrast ? (!palette.rounded && !palette.shadow)
                              : (palette.border == fusion::tsf::blend_color(
                                                      palette.background,
                                                      palette.dark ? RGB(255, 255, 255)
                                                                   : RGB(0, 0, 0),
                                                      20)));
  // A High Contrast palette would use system colours only and no decorative transparency.
  if (palette.high_contrast) {
    CHECK(palette.background == GetSysColor(COLOR_WINDOW));
    CHECK(palette.text == GetSysColor(COLOR_WINDOWTEXT));
    CHECK(palette.selection == GetSysColor(COLOR_HIGHLIGHT));
    CHECK(palette.on_selection == GetSysColor(COLOR_HIGHLIGHTTEXT));
    CHECK(palette.disabled == GetSysColor(COLOR_GRAYTEXT));
    CHECK(palette.scroll_thumb == GetSysColor(COLOR_WINDOWTEXT));
  }

  // 4. Control placement and capacity across arrangements, DPI and pager states.
  for (int dpi : {96, 120, 144, 192}) {
    check_control_groups(fusion::CandidateLayout::Horizontal, dpi, true);
    check_control_groups(fusion::CandidateLayout::Horizontal, dpi, false);
    check_control_groups(fusion::CandidateLayout::Vertical, dpi, true);
    check_control_groups(fusion::CandidateLayout::Vertical, dpi, false);
  }
  {
    const auto metrics = layout_metrics_for(20, 96);
    const auto measure = [](const std::string &text) {
      return 10 * static_cast<int>(text.size());
    };
    fusion::CandidatePage page =
        candidate_window_layout::detail::make_page(fusion::CandidateLayout::Horizontal, 5);
    page.arrangement = fusion::CandidateArrangement::Scroll;
    page.page_size = 5;
    page.has_prev = true;
    page.has_next = true;
    fusion::tsf::LayoutMetrics with = metrics;
    with.allow_settings = true;
    fusion::tsf::LayoutLimits limits;
    limits.max_width = 1920;
    limits.max_height = 600;
    const auto plain = fusion::tsf::layout_candidate_panel(page, measure, metrics, limits);
    const auto geared = fusion::tsf::layout_candidate_panel(page, measure, with, limits);
    CHECK(plain.row_capacity == geared.row_capacity);
    CHECK(!geared.gear.empty());
    CHECK(geared.gear.bottom <= geared.slots[0].top);
  }

  // 5. Live changes on the real popup through test-owned windows and injected display state.
  {
    fusion::tsf::CandidateView view(read_test_cursor);
    view.set_display_reader(read_test_display);
    view.set_immersive_probe(false);
    view.set_tray_bridge(fusion::tsf::CandidateView::no_tray_bridge());
    CHECK(view.ensure_created(nullptr, nullptr, 0, nullptr, false));
    auto page = candidate_window_layout::detail::make_page(fusion::CandidateLayout::Horizontal, 5);
    view.show(page, POINT{40, 40});
    CHECK(view.visible());
    CHECK(view.dpi() == 96);
    CHECK(view.palette().high_contrast == palette.high_contrast);

    // A theme/accent/High Contrast notification refreshes both surfaces without moving a
    // visible page or reviving a hidden one.
    const int capacity_before = view.row_capacity();
    const int old_width = view.layout().width;
    SendMessageW(view.window(), WM_THEMECHANGED, 0, 0);
    SendMessageW(view.window(), WM_SYSCOLORCHANGE, 0, 0);
    SendMessageW(view.window(), WM_SETTINGCHANGE, 0, 0);
    CHECK(view.visible());
    CHECK(view.layout().width == old_width);
    CHECK(view.row_capacity() == capacity_before);
    CHECK(view.palette().background == fusion::tsf::resolve_candidate_palette().background);

    // A display/work-area change reflows a visible page and reports its new measurements.
    g_dpi = 144;
    g_work = RECT{0, 0, 2560, 600};
    SendMessageW(view.window(), WM_DISPLAYCHANGE, 0, 0);
    CHECK(view.visible());
    CHECK(view.dpi() == 144);
    // A visible reflow on an automatic-scrolling page reports its measured capacity.
    auto scroll = candidate_window_layout::detail::make_page(fusion::CandidateLayout::Horizontal, 5);
    scroll.arrangement = fusion::CandidateArrangement::Scroll;
    scroll.page_size = 5;
    view.show(scroll, POINT{40, 40});
    CHECK(view.row_capacity() >= 1);
    view.show(page, POINT{40, 40});
    const auto &drawn = view.layout();
    for (const auto &slot : drawn.slots)
      CHECK(slot.empty() || (slot.right <= g_work.right && slot.bottom <= g_work.bottom));

    // A work-area change that leaves the panel's own size unchanged must still re-place a
    // popup that now sits outside the new work area (e.g. resolution reduced or taskbar
    // enlarged near the bottom edge). Colour-only notifications still do not move it.
    g_dpi = 96;
    g_work = RECT{0, 0, 2000, 600};
    view.show(page, POINT{1950, 560});
    const int placed_width = view.layout().width;
    const int placed_height = view.layout().height;
    RECT before_rect{};
    GetWindowRect(view.window(), &before_rect);
    CHECK(before_rect.right - before_rect.left == placed_width);
    CHECK(before_rect.bottom - before_rect.top == placed_height);
    g_work = RECT{0, 0, 1200, 400};
    SendMessageW(view.window(), WM_SETTINGCHANGE, 0, 0);
    CHECK(view.layout().width == placed_width);
    CHECK(view.layout().height == placed_height);
    RECT after_rect{};
    GetWindowRect(view.window(), &after_rect);
    CHECK(after_rect.left >= 0 && after_rect.top >= 0);
    CHECK(after_rect.right <= 1200 && after_rect.bottom <= 400);

    // A hidden page never reappears on any of those notifications.
    view.hide();
    CHECK(!view.visible());
    g_dpi = 96;
    SendMessageW(view.window(), WM_DPICHANGED, 0, 0);
    SendMessageW(view.window(), WM_DISPLAYCHANGE, 0, 0);
    SendMessageW(view.window(), WM_THEMECHANGED, 0, 0);
    SendMessageW(view.window(), WM_SYSCOLORCHANGE, 0, 0);
    SendMessageW(view.window(), WM_SETTINGCHANGE, 0, 0);
    CHECK(!view.visible());
    view.destroy();
  }

  // 6. GDI objects stay stable after warm-up across repeated show/hover/refresh/hide cycles.
  {
    fusion::tsf::CandidateView view(read_test_cursor);
    view.set_display_reader(read_test_display);
    view.set_immersive_probe(false);
    view.set_tray_bridge(fusion::tsf::CandidateView::no_tray_bridge());
    CHECK(view.ensure_created(nullptr, nullptr, 0, nullptr, false));
    auto page = candidate_window_layout::detail::make_page(fusion::CandidateLayout::Horizontal, 5);
    for (int i = 0; i < 6; ++i) {
      view.show(page, POINT{40, 40});
      SendMessageW(view.window(), WM_THEMECHANGED, 0, 0);
      view.hide();
    }
    const DWORD baseline = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    for (int i = 0; i < 40; ++i) {
      view.show(page, POINT{40, 40});
      SendMessageW(view.window(), WM_THEMECHANGED, 0, 0);
      if (i % 2 == 0) {
        g_dpi = 144;
        SendMessageW(view.window(), WM_DISPLAYCHANGE, 0, 0);
      } else {
        g_dpi = 96;
        SendMessageW(view.window(), WM_DISPLAYCHANGE, 0, 0);
      }
      view.hide();
    }
    const DWORD after = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    CHECK(baseline != 0 && after != 0);
    CHECK(after <= baseline + 4);
    view.destroy();
  }

  // 7. D4 geometry coverage across layouts, widths, paging states and gear on/off.
  check_geometry_coverage();
  check_capacity_unchanged();
  check_rendered_pixels();
  check_selection_mask_equivalence();
  check_panel_outline();
  check_tip_corners();

  // 8. B5: the palette and rounding seam. A refused compositor rounding falls back to
  //    square outline (rounded_applied false) while the palette keeps its shadow; an
  //    accepted call applies rounding on Windows 11; Windows 10 uses square corners.
  {
    fusion::tsf::SystemAppearance appearance;
    appearance.theme_known = true;
    appearance.light_theme = true;
    appearance.accent_known = true;
    appearance.accent = RGB(0x00, 0x67, 0xC0);
    appearance.windows_11 = true;

    fusion::tsf::CandidateView refused(read_test_cursor);
    refused.set_display_reader(read_test_display);
    refused.set_immersive_probe(false);
    refused.set_tray_bridge(fusion::tsf::CandidateView::no_tray_bridge());
    refused.set_appearance_override(appearance);
    refused.set_dwm_applier(&refuse_dwm);
    CHECK(refused.ensure_created(nullptr, nullptr, 0, nullptr, false));
    auto page = candidate_window_layout::detail::make_page(fusion::CandidateLayout::Horizontal, 5);
    refused.show(page, POINT{40, 40});
    CHECK(refused.palette().rounded && refused.palette().shadow);
    CHECK(!refused.rounded_applied());
    refused.destroy();

    fusion::tsf::CandidateView accepted(read_test_cursor);
    accepted.set_display_reader(read_test_display);
    accepted.set_immersive_probe(false);
    accepted.set_tray_bridge(fusion::tsf::CandidateView::no_tray_bridge());
    accepted.set_appearance_override(appearance);
    accepted.set_dwm_applier(&accept_dwm);
    CHECK(accepted.ensure_created(nullptr, nullptr, 0, nullptr, false));
    accepted.show(page, POINT{40, 40});
    CHECK(accepted.palette().rounded && accepted.palette().shadow);
    CHECK(accepted.rounded_applied());
    accepted.destroy();

    fusion::tsf::SystemAppearance win10 = appearance;
    win10.windows_11 = false;
    fusion::tsf::CandidateView square(read_test_cursor);
    square.set_display_reader(read_test_display);
    square.set_immersive_probe(false);
    square.set_tray_bridge(fusion::tsf::CandidateView::no_tray_bridge());
    square.set_appearance_override(win10);
    square.set_dwm_applier(&accept_dwm);
    CHECK(square.ensure_created(nullptr, nullptr, 0, nullptr, false));
    square.show(page, POINT{40, 40});
    CHECK(!square.palette().rounded && square.palette().shadow);
    CHECK(!square.rounded_applied());
    square.destroy();
  }

  // 8b. X3: DWMWA_BORDER_COLOR (34) goes through the DWM seam for both the panel and the
  //     full-text box: DWMWA_COLOR_NONE (0xFFFFFFFE) when rounding is applied and
  //     DWMWA_COLOR_DEFAULT (0xFFFFFFFF) otherwise and in High Contrast. Failures are ignored.
  {
    fusion::tsf::SystemAppearance light;
    light.theme_known = true;
    light.light_theme = true;
    light.windows_11 = true;
    light.accent_known = true;
    light.accent = RGB(0x00, 0x78, 0xD4);
    light.accent_palette_known = true;
    light.accent_light2 = RGB(0x4C, 0xC2, 0xFF);
    light.accent_dark1 = RGB(0x00, 0x67, 0xC0);

    fusion::tsf::SystemAppearance dark = light;
    dark.light_theme = false;
    fusion::tsf::SystemAppearance hc = light;
    hc.high_contrast = true;
    hc.window = RGB(0, 0, 0);
    hc.window_text = RGB(255, 255, 255);
    hc.highlight = RGB(255, 255, 0);
    hc.highlight_text = RGB(0, 0, 0);
    fusion::tsf::SystemAppearance win10 = light;
    win10.windows_11 = false;

    const auto run_case = [](const char *name, fusion::tsf::SystemAppearance appearance,
                             fusion::tsf::CandidateView::DwmAttributeApplier applier,
                             bool expect_rounded, DWORD expected_border) {
      (void)name;
      g_dwm_calls.clear();
      fusion::tsf::CandidateView view(read_test_cursor);
      view.set_display_reader(read_test_display);
      view.set_immersive_probe(false);
      view.set_tray_bridge(fusion::tsf::CandidateView::no_tray_bridge());
      view.set_appearance_override(appearance);
      view.set_dwm_applier(applier);
      CHECK(view.ensure_created(nullptr, nullptr, 0, nullptr, false));
      g_dwm_calls.clear(); // record only the calls made for the shown page's palette
      fusion::CandidatePage page;
      page.layout = fusion::CandidateLayout::Horizontal;
      page.cursor_index = 0;
      fusion::CandidateEntry entry;
      entry.label = "1. ";
      for (int i = 0; i < 30; ++i)
        entry.text += "很";
      entry.comment = "border-comment";
      page.entries.push_back(entry);
      view.show(page, POINT{40, 40});
      CHECK(view.rounded_applied() == expect_rounded);
      const auto check_window = [&](HWND hwnd, bool present) {
        CHECK((hwnd != nullptr) == present);
        if (hwnd == nullptr)
          return;
        int last33 = -1;
        int last34 = -1;
        DWORD value33 = 0;
        DWORD value34 = 0;
        for (std::size_t i = 0; i < g_dwm_calls.size(); ++i) {
          if (g_dwm_calls[i].hwnd != hwnd)
            continue;
          if (g_dwm_calls[i].attr == 33) {
            last33 = static_cast<int>(i);
            value33 = g_dwm_calls[i].value;
          } else if (g_dwm_calls[i].attr == 34) {
            last34 = static_cast<int>(i);
            value34 = g_dwm_calls[i].value;
          }
        }
        CHECK(last33 >= 0 && last34 > last33);
        CHECK(value33 == (view.palette().rounded ? 2u : 1u));
        CHECK(value34 == expected_border);
      };
      check_window(view.window(), true);
      check_window(view.tip_window(), true); // long clipped entry opens the full-text box
      if (view.tip_window() != nullptr)
        CHECK(view.tip_rounded_applied() == expect_rounded);
      view.destroy();
    };

    run_case("light rounded", light, &record_dwm_ok, true, 0xFFFFFFFEul);
    run_case("dark rounded", dark, &record_dwm_ok, true, 0xFFFFFFFEul);
    run_case("high contrast", hc, &record_dwm_ok, false, 0xFFFFFFFFul);
    run_case("windows 10 unrounded", win10, &record_dwm_ok, false, 0xFFFFFFFFul);
    run_case("rounding refused restores default border", light, &record_dwm_round_refused,
             false, 0xFFFFFFFFul);
    run_case("border failure ignored while rounded", light, &record_dwm_border_fail, true,
             0xFFFFFFFEul);
  }

  // 9. B6: the detail box paints body, index and comment fragments by their role, using the
  //    same colour decision as the panel.
  {
    fusion::tsf::SystemAppearance appearance;
    appearance.theme_known = true;
    appearance.light_theme = true;
    appearance.accent_known = true;
    appearance.accent = RGB(0x00, 0x67, 0xC0);
    appearance.windows_11 = true;

    fusion::tsf::CandidateView view(read_test_cursor);
    view.set_display_reader(read_test_display);
    view.set_immersive_probe(false);
    view.set_tray_bridge(fusion::tsf::CandidateView::no_tray_bridge());
    view.set_appearance_override(appearance);
    view.set_dwm_applier(&accept_dwm);
    CHECK(view.ensure_created(nullptr, nullptr, 0, nullptr, false));
    fusion::CandidatePage page;
    page.layout = fusion::CandidateLayout::Horizontal;
    page.cursor_index = 0;
    fusion::CandidateEntry entry;
    entry.label = "1. ";
    for (int i = 0; i < 30; ++i)
      entry.text += "很";
    entry.comment = "a-comment-at-the-end";
    page.entries.push_back(entry);
    view.show(page, POINT{40, 40});
    CHECK(view.tip_window() != nullptr && IsWindowVisible(view.tip_window()));
    if (view.tip_window() != nullptr) {
      const auto &tip_palette = view.palette();
      bool saw_comment = false;
      bool saw_body = false;
      for (const auto &line : view.tip_lines()) {
        for (const auto &fragment : line) {
          CHECK(!fragment.text.empty());
          CHECK(fragment.width >= 0);
          if (fragment.role == fusion::tsf::TextRole::Comment)
            saw_comment = true;
          if (fragment.role == fusion::tsf::TextRole::Body)
            saw_body = true;
        }
      }
      CHECK(saw_comment && saw_body);
      CHECK(fusion::tsf::text_color_for(tip_palette, fusion::tsf::TextRole::Comment, false) ==
            tip_palette.comment);
      CHECK(tip_palette.comment != tip_palette.text);
    }
    view.destroy();
  }

  // 10. C3: the Settings preview's index scale matches the one native constant.
  {
    const char *source_dir = FUSION_SOURCE_DIR;
    std::ifstream file(std::string(source_dir) +
                       "/src/settings-winui3/FusionSettings.App/Views/AppearancePage.cs");
    CHECK(file.good());
    std::string line;
    int cs_scale = -1;
    bool uses_scale = false;
    while (std::getline(file, line)) {
      const auto pos = line.find("IndexScalePercent");
      if (pos != std::string::npos) {
        const auto eq = line.find('=', pos);
        if (eq != std::string::npos) {
          std::size_t at = eq + 1;
          while (at < line.size() && line[at] != '-' && (line[at] < '0' || line[at] > '9'))
            ++at;
          if (at < line.size()) {
            const bool negative = line[at] == '-';
            if (negative)
              ++at;
            int value = 0;
            bool any = false;
            while (at < line.size() && line[at] >= '0' && line[at] <= '9') {
              value = value * 10 + (line[at] - '0');
              any = true;
              ++at;
            }
            if (any)
              cs_scale = negative ? -value : value;
          }
        }
      }
      if (line.find("bodySize * IndexScalePercent") != std::string::npos)
        uses_scale = true;
    }
    CHECK(cs_scale == fusion::tsf::kIndexScalePercent);
    CHECK(uses_scale);
  }

  CHECK(fusion::tsf::CandidateView::production_tray_lookup_count() == 0);

  if (failures != 0) {
    std::fprintf(stderr, "candidate_appearance: %d check(s) failed\n", failures);
    return 1;
  }
  std::printf("PASS candidate_appearance\n");
  return 0;
}
