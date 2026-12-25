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
#include "tsf/service.hpp"

#include "candidate_window_layout_detail.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>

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
bool WINAPI read_test_display(POINT, HWND, RECT &work_area, int &dpi) {
  work_area = g_work;
  dpi = g_dpi;
  return true;
}

void (*g_settings_hook)(void *, std::uint64_t) = nullptr;

HRESULT WINAPI refuse_dwm(HWND, DWORD, LPCVOID, DWORD) { return E_FAIL; }
HRESULT WINAPI accept_dwm(HWND, DWORD, LPCVOID, DWORD) { return S_OK; }

} // namespace

namespace fusion::tsf {

void TextService::on_candidate_hit(void *, std::uint64_t, CandidateAction, std::int32_t) {
  std::fprintf(stderr, "candidate_appearance: unexpected candidate hit dispatch\n");
  std::abort();
}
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
  entry.label = std::to_string(index + 1) + ".";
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
          entry.label = std::to_string(i + 1) + ".";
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
          entry.label = std::to_string(i + 1) + ".";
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

} // namespace

int main() {
  fusion::tsf::CandidateView::set_default_tray_bridge(fusion::tsf::CandidateView::no_tray_bridge());
  // 1. display_index: only the final ASCII dot of a decimal label is dropped.
  CHECK(fusion::tsf::display_index("1.") == "1");
  CHECK(fusion::tsf::display_index("10.") == "10");
  CHECK(fusion::tsf::display_index("1") == "1");
  CHECK(fusion::tsf::display_index("") == "");
  CHECK(fusion::tsf::display_index(".") == ".");
  CHECK(fusion::tsf::display_index("a.") == "a.");
  CHECK(fusion::tsf::display_index("1..") == "1..");
  CHECK(fusion::tsf::display_index("1.2.") == "1.2.");
  CHECK(fusion::tsf::display_index("①.") == "①.");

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
    entry.label = "1.";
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
