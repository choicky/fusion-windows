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

const fusion::tsf::CandidateView::TrayBridge *g_bridge = nullptr;
void (*g_settings_hook)(void *, std::uint64_t) = nullptr;

bool bridge_available(void *context) {
  return g_bridge != nullptr && g_bridge->available != nullptr
             ? g_bridge->available(context)
             : false;
}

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

} // namespace

int main() {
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
    fusion::tsf::CandidateView::TrayBridge bridge{bridge_available, nullptr, nullptr};
    g_bridge = &bridge;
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
    g_bridge = nullptr;
  }

  // 6. GDI objects stay stable after warm-up across repeated show/hover/refresh/hide cycles.
  {
    fusion::tsf::CandidateView view(read_test_cursor);
    view.set_display_reader(read_test_display);
    view.set_immersive_probe(false);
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

  if (failures != 0) {
    std::fprintf(stderr, "candidate_appearance: %d check(s) failed\n", failures);
    return 1;
  }
  std::printf("PASS candidate_appearance\n");
  return 0;
}
