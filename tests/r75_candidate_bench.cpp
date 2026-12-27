// R75 test-only measurement harness. Never registered as a CTest and never shipped.
//
// Drives the real CandidateView window, reflow and WM_PAINT path with deterministic synthetic
// pages and an injected display reader, so the same machine, build mode, DPI, fonts, warm-up
// and iteration count can be repeated on the baseline commit and on the final head.
//
// Usage: r75_candidate_bench.exe [iterations] [owner_toggle_interval] [mode] [dpi]
//   mode: "fixed" (default) repeats one page; "vary" changes the text, and so the selected
//         width, on every iteration (run without the full-text box).
//   dpi:  0 (default) keeps the original 96/120 owner-cycle; 96 or 192 pins the display DPI.
// Output: the effective display DPI and work area the view really used; a configuration
// whose effective display differs from the requested one is printed as not comparable and
// emits no timing figure. Otherwise one RESULT line per metric, with sample count, median
// and p95 in nanoseconds, plus GDI object counts before/after warm-up and after the cycles.

#include "fusion/backend.hpp"
#if defined(R75_BENCH_HAS_SETTINGS)
#include "fusion/tray_settings_request.hpp"
#endif
#include "tsf/candidate_presentation.hpp"
#include "tsf/candidate_view.hpp"
#include "tsf/service.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <numeric>
#include <string>
#include <vector>

namespace fusion::tsf {
void TextService::on_candidate_hit(void *, std::uint64_t, CandidateAction, std::int32_t) {}
void TextService::note_layout_change(void *, std::uint64_t) {}
void TextService::place_candidate_from_anchor(void *, std::uint64_t) {}
#ifdef R75_BENCH_HAS_CAPACITY
void TextService::note_candidate_capacity(void *, std::uint64_t, int) {}
#endif
#ifdef R75_BENCH_HAS_SETTINGS
void TextService::on_candidate_settings_request(void *, std::uint64_t) {}
#endif
} // namespace fusion::tsf

namespace {

RECT bench_work = {0, 0, 2000, 600};
int bench_dpi = 96;
POINT bench_anchor = {220, 220};
bool read_bench_display(POINT, HWND, RECT &work, int &dpi) {
  work = bench_work;
  dpi = bench_dpi;
  return true;
}

// A display-seam view uses the benchmark's injected display verbatim; an older view
// (2939ac9) has no seam and resolves the real monitor at the anchor itself. Read back the
// geometry the view actually used so a mismatched run is reported, never mislabelled.
template <typename View>
inline constexpr bool has_display_seam =
    requires(View &view, bool (*reader)(POINT, HWND, RECT &, int &)) {
      view.set_display_reader(reader);
    };

template <typename View>
RECT effective_work_area(const View &view, POINT anchor) {
  if constexpr (has_display_seam<View>) {
    (void)view;
    (void)anchor;
    return bench_work;
  } else {
    (void)view;
    const HMONITOR monitor = MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(monitor, &info))
      return info.rcWork;
    return RECT{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
  }
}

bool same_rect(const RECT &a, const RECT &b) {
  return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

fusion::CandidatePage make_bench_page(bool scroll, fusion::CandidateLayout layout, bool detail) {
  fusion::CandidatePage page;
  page.arrangement = scroll ? fusion::CandidateArrangement::Scroll
                            : fusion::CandidateArrangement::Page;
  page.layout = layout;
  page.page_size = 5;
  page.window_first_page = 0;
  page.current_page = 0;
  page.total_pages = 3;
  page.has_prev = false;
  page.has_next = true;
  page.aux_up = "ni";
  page.cursor_index = 0;
  for (int index = 0; index < 10; ++index) {
    fusion::CandidateEntry entry;
    entry.label = std::to_string(index + 1) + ". ";
    entry.text = "候选" + std::to_string(index + 1);
    entry.comment = "c" + std::to_string(index);
    page.entries.push_back(std::move(entry));
  }
  if (detail) {
    // A long highlighted candidate forces the full-text detail popup to be shown and painted.
    page.entries[0].text.clear();
    for (int i = 0; i < 24; ++i)
      page.entries[0].text += "很长的候选内容";
    page.entries[0].comment.clear();
  }
  return page;
}

// PR #95 added the injected display seam; keep one harness runnable on 2939ac9 and on the
// final head without changing the baseline product code.
template <typename View, typename Reader>
void maybe_set_display_reader(View &view, Reader reader) {
  if constexpr (requires { view.set_display_reader(reader); })
    view.set_display_reader(reader);
}

template <typename View>
void maybe_set_no_tray(View &view) {
  if constexpr (requires {
                  View::no_tray_bridge();
                  view.set_tray_bridge(View::no_tray_bridge());
                })
    view.set_tray_bridge(View::no_tray_bridge());
}

#if defined(R75_BENCH_HAS_SETTINGS)
bool isolated_available(void *context) {
  const HWND hwnd = static_cast<HWND>(context);
  return fusion::tray_settings::is_tray_ready(hwnd) && IsWindow(hwnd) != FALSE;
}

LRESULT CALLBACK bench_receiver_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  return DefWindowProcW(hwnd, message, wparam, lparam);
}
#endif

void drain() {
  MSG msg{};
  while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
}

void paint_now(HWND hwnd) {
  InvalidateRect(hwnd, nullptr, TRUE);
  UpdateWindow(hwnd);
}

void report_metric(const std::vector<double> samples, const char *arrangement, int detail,
                   const char *phase, const char *metric) {
  if (samples.empty())
    return;
  auto sorted = samples;
  std::sort(sorted.begin(), sorted.end());
  const double median = sorted.size() % 2 == 0
                            ? (sorted[sorted.size() / 2 - 1] + sorted[sorted.size() / 2]) / 2.0
                            : sorted[sorted.size() / 2];
  const std::size_t p95_index = (std::min)(
      sorted.size() - 1, static_cast<std::size_t>((sorted.size() * 95 + 99) / 100 - 1));
  std::printf("RESULT arrangement=%s detail=%d phase=%s metric=%s n=%zu median=%.1f p95=%.1f\n",
              arrangement, detail, phase, metric, sorted.size(), median, sorted[p95_index]);
}

using Clock = std::chrono::steady_clock;
double elapsed_ns(Clock::time_point from, Clock::time_point to) {
  return std::chrono::duration<double, std::nano>(to - from).count();
}

} // namespace

int main(int argc, char **argv) {
  unsigned iterations = argc > 1 ? static_cast<unsigned>(std::atoi(argv[1])) : 120;
  unsigned owner_interval = argc > 2 ? static_cast<unsigned>(std::atoi(argv[2])) : 20;
  const char *const mode = argc > 3 ? argv[3] : "fixed";
  const bool vary_width = std::strcmp(mode, "vary") == 0;
  int pinned_dpi = argc > 4 ? std::atoi(argv[4]) : 0;
  if (pinned_dpi < 0 || pinned_dpi > 960)
    pinned_dpi = 0;
  if (iterations < 10)
    iterations = 10;
  if (owner_interval < 2)
    owner_interval = 2;

  bench_work = RECT{0, 0, 2000, 600};
  bench_dpi = pinned_dpi > 0 ? pinned_dpi : 96;
  std::printf("RESULT config mode=%s requested_dpi=%d requested_work=%ld,%ld,%ld,%ld "
              "owner_interval=%u iterations=%u\n",
              vary_width ? "vary" : "fixed", pinned_dpi, bench_work.left, bench_work.top,
              bench_work.right, bench_work.bottom, owner_interval, iterations);

  HWND owner_a = CreateWindowExW(0, L"STATIC", L"bench-owner-a", WS_POPUP, 0, 0, 40, 40,
                                 nullptr, nullptr, nullptr, nullptr);
  HWND owner_b = CreateWindowExW(0, L"STATIC", L"bench-owner-b", WS_POPUP, 0, 0, 40, 40,
                                 nullptr, nullptr, nullptr, nullptr);
  if (owner_a == nullptr || owner_b == nullptr)
    return 2;

  fusion::tsf::CandidateView view;
  maybe_set_display_reader(view, &read_bench_display);
  maybe_set_no_tray(view);
  if (!view.ensure_created(nullptr, nullptr, 0, owner_a, true))
    return 2;
  drain();

  const unsigned long gdi_initial = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
  unsigned long gdi_peak = gdi_initial;

  for (int a = 0; a < 3; ++a) {
    const bool scroll = a == 2;
    const auto layout = a == 1 ? fusion::CandidateLayout::Vertical
                               : fusion::CandidateLayout::Horizontal;
    const char *name = a == 0 ? "horizontal" : (a == 1 ? "vertical" : "scroll");
    for (int d = 0; d < 2; ++d) {
      if (vary_width && d != 0)
        continue; // the width-varying mode measures without the full-text box
      const bool detail = d != 0;
      auto page = make_bench_page(scroll, layout, detail);
      if (vary_width) {
        // Five entries keep every column within the work-area share, so the selected slot
        // width follows the varied text instead of a budget cap.
        while (page.entries.size() > 5)
          page.entries.pop_back();
      }
      std::vector<double> cold_show, cold_paint, warm_show, warm_paint;
      int last_selected_width = -1;
      bool comparable = true;
      bool display_checked = false;
      for (unsigned i = 0; i < iterations; ++i) {
        if (vary_width) {
          // Every iteration changes the text length (wrapping 8 back to 1). Vertical panels
          // start above the minimum column width so their selected width follows the text as
          // well.
          const int length = 1 + static_cast<int>(i % 8u) +
                             (layout == fusion::CandidateLayout::Vertical ? 11 : 0);
          std::string text;
          for (int c = 0; c < length; ++c)
            text += "候";
          for (auto &entry : page.entries) {
            entry.text = text;
            entry.comment.clear();
          }
        }
        // Every owner_interval cycles: hide, owner replacement, DPI switch, hover, teardown.
        if (i > 0 && i % owner_interval == 0) {
          view.hide();
          drain();
          const HWND next_owner = i % (owner_interval * 2) == 0 ? owner_b : owner_a;
          view.ensure_created(nullptr, nullptr, 0, next_owner, true);
          if (pinned_dpi == 0) {
            bench_dpi = bench_dpi == 96 ? 120 : 96;
            RECT suggested{0, 0, 500, 300};
            SendMessageW(view.window(), WM_DPICHANGED,
                         MAKEWPARAM(bench_dpi, bench_dpi), reinterpret_cast<LPARAM>(&suggested));
          }
          drain();
        }
        const auto start = Clock::now();
        view.show(page, bench_anchor);
        paint_now(view.window());
        if (detail && view.tip_window() != nullptr)
          paint_now(view.tip_window());
        const auto shown = Clock::now();
        if (!display_checked) {
          display_checked = true;
          const int effective_dpi = view.dpi();
          const RECT effective_work = effective_work_area(view, bench_anchor);
          const bool dpi_matches = pinned_dpi <= 0 || effective_dpi == pinned_dpi;
          const bool work_matches = same_rect(effective_work, bench_work);
          comparable = dpi_matches && work_matches;
          std::printf("RESULT display arrangement=%s detail=%d requested_dpi=%d "
                      "requested_work=%ld,%ld,%ld,%ld effective_dpi=%d "
                      "effective_work=%ld,%ld,%ld,%ld dpi_matches=%d work_area_matches=%d "
                      "comparable=%d\n",
                      name, d, pinned_dpi, bench_work.left, bench_work.top, bench_work.right,
                      bench_work.bottom, effective_dpi, effective_work.left, effective_work.top,
                      effective_work.right, effective_work.bottom, dpi_matches ? 1 : 0,
                      work_matches ? 1 : 0, comparable ? 1 : 0);
          if (!comparable)
            break;
        }
        if (vary_width) {
          const auto &slot = view.layout().slots[0];
          const int selected_width = slot.right - slot.left;
          if (slot.empty() || selected_width == last_selected_width)
            return 5; // the varying mode must change the selected width every iteration
          last_selected_width = selected_width;
        }
        const bool was_cold = i < 4;
        (was_cold ? cold_show : warm_show).push_back(elapsed_ns(start, shown));

        // Independent paint-only sample on the now-visible surface.
        const auto paint_start = Clock::now();
        paint_now(view.window());
        if (detail && view.tip_window() != nullptr)
          paint_now(view.tip_window());
        const auto paint_end = Clock::now();
        (was_cold ? cold_paint : warm_paint).push_back(elapsed_ns(paint_start, paint_end));

        // A hover over the first slot exercises the pointer/tip path.
        const auto &slot = view.layout().slots[0];
        if (!slot.empty()) {
          SendMessageW(view.window(), WM_MOUSEMOVE, 0,
                       MAKELPARAM((slot.left + slot.right) / 2, (slot.top + slot.bottom) / 2));
        }
        drain();
        const unsigned long current = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
        if (current > gdi_peak)
          gdi_peak = current;
      }
      if (comparable) {
        report_metric({cold_show}, name, d, "cold", "show_ns");
        report_metric({warm_show}, name, d, "warm", "show_ns");
        report_metric({cold_paint}, name, d, "cold", "paint_ns");
        report_metric({warm_paint}, name, d, "warm", "paint_ns");
        std::printf("RESULT arrangement=%s detail=%d metric=show_samples n=%zu\n", name,
                    d, warm_show.size());
      } else {
        std::printf("RESULT status arrangement=%s detail=%d comparable=0 "
                    "reason=display_geometry_mismatch\n",
                    name, d);
      }
    }
  }
#if defined(R75_BENCH_HAS_SETTINGS)
  // D6: cost of the availability check per show, measured separately with an isolated
  // receiver window (present = ready, absent = not ready). No output is optimized here:
  // the numbers are reported as measured.
  {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = bench_receiver_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"FusionR75BenchReceiver";
    RegisterClassExW(&wc);
    HWND receiver = CreateWindowExW(0, wc.lpszClassName, L"FusionR75BenchReceiver", WS_OVERLAPPED,
                                    0, 0, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr),
                                    nullptr);
    if (receiver != nullptr) {
      std::vector<double> present, absent;
      for (int round = 0; round < 2; ++round) {
        const bool ready = round == 0;
        fusion::tray_settings::set_tray_ready(receiver, ready);
        for (int warm = 0; warm < 16; ++warm)
          (void)isolated_available(receiver);
        auto &samples = ready ? present : absent;
        samples.reserve(iterations);
        for (unsigned i = 0; i < iterations; ++i) {
          const auto start = Clock::now();
          const bool available = isolated_available(receiver);
          const auto end = Clock::now();
          if (available != ready)
            return 4;
          samples.push_back(elapsed_ns(start, end));
        }
      }
      fusion::tray_settings::set_tray_ready(receiver, false);
      auto report = [](const std::vector<double> &samples, const char *tray) {
        auto sorted = samples;
        std::sort(sorted.begin(), sorted.end());
        const double median = sorted.size() % 2 == 0
                                  ? (sorted[sorted.size() / 2 - 1] + sorted[sorted.size() / 2]) / 2.0
                                  : sorted[sorted.size() / 2];
        const std::size_t p95_index = (std::min)(
            sorted.size() - 1, static_cast<std::size_t>((sorted.size() * 95 + 99) / 100 - 1));
        std::printf("RESULT arrangement=all detail=0 phase=warm metric=availability_check_ns "
                    "tray=%s n=%zu median=%.1f p95=%.1f\n",
                    tray, sorted.size(), median, sorted[p95_index]);
      };
      report(present, "present");
      report(absent, "absent");
      DestroyWindow(receiver);
    }
  }
#endif

  view.hide();
  view.destroy();
  drain();
#if defined(R75_BENCH_HAS_SETTINGS)
  if (fusion::tsf::CandidateView::production_tray_lookup_count() != 0)
    return 3;
#endif
  DestroyWindow(owner_a);
  DestroyWindow(owner_b);
  const unsigned long gdi_final = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
  std::printf("RESULT gdi initial=%lu peak=%lu final=%lu delta=%ld iterations=%u\n",
              gdi_initial, gdi_peak, gdi_final, static_cast<long>(gdi_final) - static_cast<long>(gdi_initial),
              iterations);
  return 0;
}
