#include "tsf/candidate_view.hpp"

#include "tsf/candidate_view_internal.hpp"

#include <windows.h>
#include <windowsx.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace fusion::tsf {
namespace detail = candidate_view_detail;

namespace {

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

void fill_rect(HDC dc, const LayoutRect &rect, COLORREF color) {
  if (rect.empty())
    return;
  ScopedBrush brush(color);
  RECT cell = detail::to_rect(rect);
  if (brush.handle != nullptr)
    FillRect(dc, &cell, brush.handle);
}

void draw_rounded_surface(HDC dc, const LayoutRect &rect, COLORREF fill, COLORREF border,
                          int radius, bool rounded) {
  if (rect.empty())
    return;
  RECT cell = detail::to_rect(rect);
  ScopedBrush brush(fill);
  ScopedPen pen(border);
  HGDIOBJ previous_brush = SelectObject(dc, brush.handle);
  HGDIOBJ previous_pen = SelectObject(dc, pen.handle);
  if (rounded)
    RoundRect(dc, cell.left, cell.top, cell.right, cell.bottom, radius * 2, radius * 2);
  else
    Rectangle(dc, cell.left, cell.top, cell.right, cell.bottom);
  SelectObject(dc, previous_brush);
  SelectObject(dc, previous_pen);
}

} // namespace

bool CandidateView::register_tip_class() {
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = CandidateView::tip_window_proc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
  wc.lpszClassName = detail::kTipClassName;
  return RegisterClassExW(&wc) != 0;
}

void CandidateView::update_tip(std::int32_t index) {
  cancel_tip_close();
  const bool wanted = index >= 0 && static_cast<std::size_t>(index) < page_.entries.size() &&
                      layout_.slot_clipped(static_cast<std::size_t>(index)) && hwnd_ != nullptr &&
                      IsWindowVisible(hwnd_);
  const std::wstring text =
      wanted
          ? detail::to_wide(slot_full_text(page_.entries[static_cast<std::size_t>(index)]))
          : std::wstring();
  if (!wanted || text.empty()) {
    if (tip_hwnd_ != nullptr && IsWindowVisible(tip_hwnd_))
      ShowWindow(tip_hwnd_, SW_HIDE);
    tip_index_ = -1;
    tip_tracking_leave_ = false;
    tip_content_height_ = 0;
    tip_view_height_ = 0;
    tip_scroll_max_ = 0;
    tip_wrap_width_ = 0;
    tip_lines_.clear();
    return;
  }
  if (tip_hwnd_ == nullptr) {
    static const bool registered = register_tip_class();
    if (!registered)
      return;
    // Owned by the candidate popup and non-activating: it must never take focus, never
    // take activation, and never outlive the panel it belongs to. Topmost too, because it
    // describes a slot in that panel and is worthless behind it.
    const HWND tip = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
                                     detail::kTipClassName, L"Fusion", WS_POPUP, 0, 0, 1, 1, hwnd_,
                                     nullptr, GetModuleHandleW(nullptr), nullptr);
    if (tip == nullptr)
      return;
    SetWindowLongPtrW(tip, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    tip_hwnd_ = tip;
  }
  apply_window_effects();

  // A different slot starts at the top again; the same slot keeps the reader's position.
  const bool same_text = tip_index_ == index && tip_text_ == text;
  if (!same_text)
    tip_scroll_ = 0;
  tip_text_ = text;
  tip_index_ = index;

  RECT work = work_area_;
  if (work.right <= work.left || work.bottom <= work.top) {
    work = RECT{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
  }
  const int work_width = static_cast<int>(work.right - work.left);
  const int work_height = static_cast<int>(work.bottom - work.top);
  const int margin = detail::scaled(8, dpi_);
  const int padding = detail::scaled(6, dpi_);
  const int max_width = (std::max)(detail::scaled(160, dpi_), work_width / 2);

  HDC dc = GetDC(tip_hwnd_);
  if (dc == nullptr)
    return;
  HGDIOBJ previous_font = SelectObject(dc, font_for(page_.font, dpi_));
  TEXTMETRICW metrics{};
  GetTextMetricsW(dc, &metrics);
  tip_line_height_ = (std::max)(1, static_cast<int>(metrics.tmHeight));

  // One wrapping rule shared by the panel and this box: the displayed runs (smaller
  // dotless index, candidate text and comment) are measured with the same two fonts that
  // draw them, and both measurement and painting consume the same wrapped fragments.
  const LayoutMeasure measure = layout_measure(dc);
  const std::vector<DetailFragment> runs =
      detail_fragments(page_.entries[static_cast<std::size_t>(index)], measure);
  int natural_width = 0;
  for (const auto &run : runs)
    natural_width += run.width;
  const auto fragment_width = [dc, this](const std::string &piece, bool is_index) {
    const std::wstring wide = detail::to_wide(piece);
    const HGDIOBJ previous = SelectObject(dc, is_index ? index_font_ : font_);
    SIZE extent{};
    GetTextExtentPoint32W(dc, wide.c_str(), static_cast<int>(wide.size()), &extent);
    if (previous != nullptr)
      SelectObject(dc, previous);
    return static_cast<int>(extent.cx);
  };

  int width = (std::min)(natural_width + 2 * padding, max_width);
  width = (std::max)(width, detail::scaled(60, dpi_));
  const int max_height = (std::max)(tip_line_height_, work_height - 2 * margin);

  RECT panel_rect{};
  GetWindowRect(hwnd_, &panel_rect);
  const LayoutRect panel{static_cast<int>(panel_rect.left), static_cast<int>(panel_rect.top),
                         static_cast<int>(panel_rect.right), static_cast<int>(panel_rect.bottom)};
  const LayoutRect work_rect{static_cast<int>(work.left), static_cast<int>(work.top),
                             static_cast<int>(work.right), static_cast<int>(work.bottom)};

  // Place, then measure again at the width that was *actually* placed. Placement can narrow
  // the box (the free band beside the panel is narrower than the text wanted), and a
  // narrower box wraps into more lines: measuring the height against the pre-placement width
  // would set a scroll limit that stops short of the real end. The loop is bounded because
  // placement only ever narrows: the final pass wraps at the width that will be drawn.
  LayoutRect bounds;
  int content_height = 0;
  int requested_width = width;
  for (int attempt = 0; attempt < 3; ++attempt) {
    const int wrap_width = (std::max)(1, requested_width - 2 * padding);
    tip_lines_ = wrap_detail_runs(runs, wrap_width, fragment_width);
    content_height = tip_line_height_ * static_cast<int>(tip_lines_.size());
    const int wanted_height = (std::min)(content_height + 2 * padding, max_height);
    bounds = place_fulltext_tip(panel, work_rect, requested_width, wanted_height,
                                detail::scaled(2, dpi_));
    if (bounds.empty())
      break; // no free band: the caller hides the box rather than covering the candidates
    const int placed = bounds.right - bounds.left;
    if (placed >= requested_width)
      break; // converged: the wrap above used the width it will be drawn at
    requested_width = placed;
  }
  if (previous_font != nullptr)
    SelectObject(dc, previous_font);
  ReleaseDC(tip_hwnd_, dc);

  if (bounds.empty() || bounds.right <= bounds.left || bounds.bottom <= bounds.top) {
    // The panel leaves no room for the text anywhere on this work area. Showing it over the
    // candidates would take their clicks, so it is not shown at all.
    if (IsWindowVisible(tip_hwnd_))
      ShowWindow(tip_hwnd_, SW_HIDE);
    tip_index_ = -1;
    tip_tracking_leave_ = false;
    tip_content_height_ = 0;
    tip_view_height_ = 0;
    tip_scroll_max_ = 0;
    tip_wrap_width_ = 0;
    tip_lines_.clear();
    return;
  }

  const int placed_width = bounds.right - bounds.left;
  const int placed_height = bounds.bottom - bounds.top;
  tip_padding_ = padding;
  tip_content_height_ = content_height;
  // Both the wrapping and the painting use this one width (client width minus padding),
  // so a line is drawn where it was counted.
  tip_wrap_width_ = (std::max)(1, placed_width - 2 * padding);

  // The scroll extent is a property of the box the reader actually gets: the visible height
  // comes from the placed height, and the maximum scroll is exactly the text that does not
  // fit inside it.
  tip_view_height_ = (std::max)(0, placed_height - 2 * padding);
  tip_scroll_max_ = (std::max)(0, content_height - tip_view_height_);
  tip_scroll_ = (std::min)(tip_scroll_, tip_scroll_max_);

  // A text that needs scrolling has to receive the wheel, so it stops being click-through
  // while it is scrollable; one that fits stays fully transparent, so nothing about it can
  // intercept the pointer. Neither form can be activated, and a click on it is ignored.
  LONG_PTR style = GetWindowLongPtrW(tip_hwnd_, GWL_EXSTYLE);
  style |= WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST;
  if (tip_scroll_max_ > 0)
    style &= ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT);
  else
    style |= WS_EX_TRANSPARENT;
  SetWindowLongPtrW(tip_hwnd_, GWL_EXSTYLE, style);

  SetWindowPos(tip_hwnd_, HWND_TOPMOST, bounds.left, bounds.top, placed_width, placed_height,
               SWP_NOACTIVATE | SWP_SHOWWINDOW);
  InvalidateRect(tip_hwnd_, nullptr, TRUE);
}

void CandidateView::arm_tip_close() {
  if (hwnd_ == nullptr)
    return;
  tip_close_pending_ = true;
  SetTimer(hwnd_, tip_close_timer_id, detail::kTipCloseDelayMs, nullptr);
}

void CandidateView::cancel_tip_close() {
  if (hwnd_ != nullptr && tip_close_pending_)
    KillTimer(hwnd_, tip_close_timer_id);
  tip_close_pending_ = false;
  tip_close_rearms_ = 0;
}

void CandidateView::on_tip_close_timer() {
  if (hwnd_ != nullptr)
    KillTimer(hwnd_, tip_close_timer_id);
  tip_close_pending_ = false;
  const bool tip_shown = tip_hwnd_ != nullptr && IsWindowVisible(tip_hwnd_);
  POINT cursor{};
  read_cursor_(&cursor);
  RECT panel{};
  if (hwnd_ != nullptr)
    GetWindowRect(hwnd_, &panel);
  RECT tip{};
  if (tip_shown)
    GetWindowRect(tip_hwnd_, &tip);

  if (tip_shown && PtInRect(&tip, cursor)) {
    // The pointer reached the box: it owns the pointer now and will report its own leave.
    tip_close_rearms_ = 0;
    return;
  }
  if (PtInRect(&panel, cursor)) {
    // Back on the candidates. The panel's own WM_MOUSEMOVE has already decided what belongs
    // there, so the delay simply stops; re-deciding from the keyboard highlight here would
    // undo a hover that is still in progress.
    tip_close_rearms_ = 0;
    return;
  }
  if (tip_shown) {
    // Between the two windows, on its way from one to the other. Keep the box across the
    // gap, but only for a bounded number of delays: a pointer that stops there must not
    // leave a stale box on screen indefinitely.
    RECT span{};
    span.left = (std::min)(panel.left, tip.left);
    span.top = (std::min)(panel.top, tip.top);
    span.right = (std::max)(panel.right, tip.right);
    span.bottom = (std::max)(panel.bottom, tip.bottom);
    if (PtInRect(&span, cursor) && tip_close_rearms_ < detail::kTipCloseMaxRearms) {
      ++tip_close_rearms_;
      arm_tip_close();
      return;
    }
  }
  tip_close_rearms_ = 0;
  update_tip(-1);
}

void CandidateView::destroy_tip() {
  if (tip_hwnd_ != nullptr) {
    const HWND tip = tip_hwnd_;
    tip_hwnd_ = nullptr;
    SetWindowLongPtrW(tip, GWLP_USERDATA, 0);
    DestroyWindow(tip);
  }
  tip_index_ = -1;
  tip_text_.clear();
  tip_tracking_leave_ = false;
  tip_lines_.clear();
}

LRESULT CALLBACK CandidateView::tip_window_proc(HWND hwnd, UINT message, WPARAM wparam,
                                                LPARAM lparam) {
  auto *self = reinterpret_cast<CandidateView *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (self == nullptr)
    return DefWindowProcW(hwnd, message, wparam, lparam);
  return self->on_tip_message(hwnd, message, wparam, lparam);
}

LRESULT CandidateView::on_tip_message(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  switch (message) {
  case WM_PAINT: {
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(hwnd, &ps);
    RECT bounds{};
    GetClientRect(hwnd, &bounds);
    const CandidatePalette &palette = palette_;
    const LayoutMetrics metrics = layout_metrics_for(line_height_, dpi_);
    draw_rounded_surface(dc, LayoutRect{0, 0, bounds.right, bounds.bottom}, palette.background,
                         palette.border, metrics.corner_radius,
                         palette.rounded && !palette.high_contrast);
    SetBkMode(dc, TRANSPARENT);
    // Scrolled by moving the origin, not by re-wrapping: the wrapped fragments are laid out
    // once and the reader moves over them, so the last line is reachable exactly like the
    // first. Both fonts are restored before the scrollbar is drawn.
    SetViewportOrgEx(dc, tip_padding_, tip_padding_ - tip_scroll_, nullptr);
    for (std::size_t line = 0; line < tip_lines_.size(); ++line) {
      int x = 0;
      const int y = static_cast<int>(line) * tip_line_height_;
      for (const auto &fragment : tip_lines_[line]) {
        if (fragment.text.empty())
          continue;
        const std::wstring wide = detail::to_wide(fragment.text);
        const HGDIOBJ previous =
            SelectObject(dc, fragment.index ? index_font_ : font_);
        SetTextColor(dc, fragment.index ? palette.index : palette.text);
        TextOutW(dc, x, y, wide.c_str(), static_cast<int>(wide.size()));
        if (previous != nullptr)
          SelectObject(dc, previous);
        x += fragment.width;
      }
    }
    SetViewportOrgEx(dc, 0, 0, nullptr);
    if (tip_scroll_max_ > 0) {
      // A track, so a clipped text is visibly clipped and not just truncated: the reader can
      // see there is more and that the wheel moves it. System colours only in High Contrast.
      const int track_top = tip_padding_;
      const int track_height = (std::max)(1, static_cast<int>(bounds.bottom) - 2 * tip_padding_);
      const int thumb_height = (std::max)(detail::scaled(12, dpi_),
                                          track_height * tip_view_height_ /
                                              (std::max)(1, tip_content_height_));
      const int travel = (std::max)(0, track_height - thumb_height);
      const int thumb_top =
          track_top + (tip_scroll_max_ > 0 ? travel * tip_scroll_ / tip_scroll_max_ : 0);
      RECT track{bounds.right - detail::scaled(4, dpi_), track_top,
                 bounds.right - detail::scaled(2, dpi_), track_top + track_height};
      RECT thumb{track.left, thumb_top, track.right, thumb_top + thumb_height};
      fill_rect(dc, LayoutRect{track.left, track.top, track.right, track.bottom},
                palette.scroll_track);
      fill_rect(dc, LayoutRect{thumb.left, thumb.top, thumb.right, thumb.bottom},
                palette.scroll_thumb);
    }
    EndPaint(hwnd, &ps);
    return 0;
  }
  case WM_ERASEBKGND:
    return 1;
  case WM_MOUSEMOVE: {
    // The box took the pointer, so it is now responsible for noticing when the pointer
    // leaves it. Arm a single leave notification; without this the box would linger after the
    // pointer has gone somewhere else entirely.
    cancel_tip_close();
    if (!tip_tracking_leave_) {
      TRACKMOUSEEVENT track{};
      track.cbSize = sizeof(track);
      track.dwFlags = TME_LEAVE;
      track.hwndTrack = hwnd;
      tip_tracking_leave_ = TrackMouseEvent(&track) != 0;
    }
    return 0;
  }
  case WM_MOUSELEAVE:
    // The pointer left this box, but it may be on its way back over the candidates (or into
    // the gap between them). The delayed close decides from where it actually is; the panel
    // cancels the delay the moment the pointer lands on it.
    tip_tracking_leave_ = false;
    arm_tip_close();
    return 0;
  case WM_MOUSEWHEEL: {
    if (tip_scroll_max_ > 0) {
      const int delta = GET_WHEEL_DELTA_WPARAM(wparam);
      const int step = (std::max)(1, tip_line_height_);
      const int lines = delta / WHEEL_DELTA;
      const int moved = tip_scroll_ - lines * 3 * step;
      const int clamped = (std::max)(0, (std::min)(tip_scroll_max_, moved));
      if (clamped != tip_scroll_) {
        tip_scroll_ = clamped;
        InvalidateRect(hwnd, nullptr, TRUE);
      }
    }
    return 0;
  }
  case WM_LBUTTONUP:
  case WM_LBUTTONDOWN:
    // A click on the tooltip never selects anything: the candidate list is behind it.
    return 0;
  case WM_MOUSEACTIVATE:
    return MA_NOACTIVATE;
  case WM_POINTERACTIVATE:
    return PA_NOACTIVATE;
  case WM_NCHITTEST:
    // While the text scrolls the window takes the pointer (the wheel has to arrive
    // somewhere); a text that fits stays transparent so it cannot swallow anything.
    return tip_scroll_max_ > 0 ? HTCLIENT : HTTRANSPARENT;
  case WM_DESTROY:
    if (hwnd == tip_hwnd_)
      tip_hwnd_ = nullptr;
    return 0;
  default:
    return DefWindowProcW(hwnd, message, wparam, lparam);
  }
}
} // namespace fusion::tsf
