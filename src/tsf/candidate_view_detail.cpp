#include "tsf/candidate_view.hpp"

#include "tsf/candidate_view_internal.hpp"

#include <windows.h>
#include <windowsx.h>

#include <algorithm>
#include <string>
#include <utility>

namespace fusion::tsf {
namespace detail = candidate_view_detail;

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
                                     detail::kTipClassName, L"Fusion", WS_POPUP, 0, 0, 1, 1, hwnd_, nullptr,
                                     GetModuleHandleW(nullptr), nullptr);
    if (tip == nullptr)
      return;
    SetWindowLongPtrW(tip, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    tip_hwnd_ = tip;
  }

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

  // Width first: a short text keeps its natural width, a long one wraps at half the screen.
  SIZE natural{};
  GetTextExtentPoint32W(dc, tip_text_.c_str(), static_cast<int>(tip_text_.size()), &natural);
  int width = (std::min)(static_cast<int>(natural.cx) + 2 * padding, max_width);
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
  // placement only ever narrows: the second pass measures the width that will be drawn.
  LayoutRect bounds;
  int content_height = 0;
  int requested_width = width;
  for (int attempt = 0; attempt < 3; ++attempt) {
    const int wrap_width = (std::max)(1, requested_width - 2 * padding);
    content_height = detail::wrapped_height(dc, tip_text_, wrap_width);
    const int wanted_height = (std::min)(content_height + 2 * padding, max_height);
    bounds = place_fulltext_tip(panel, work_rect, requested_width, wanted_height, detail::scaled(2, dpi_));
    if (bounds.empty())
      break; // no free band: the caller hides the box rather than covering the candidates
    const int placed = bounds.right - bounds.left;
    if (placed >= requested_width)
      break; // converged: the measurement above used the width it will be drawn at
    requested_width = placed;
  }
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
    return;
  }

  const int placed_width = bounds.right - bounds.left;
  const int placed_height = bounds.bottom - bounds.top;
  tip_padding_ = padding;
  tip_content_height_ = content_height;
  // Both the measurement and the painting use this one width (client width minus padding),
  // so a line is wrapped where it was counted.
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
    FillRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(0, 0, 0));
    HGDIOBJ previous_font = SelectObject(dc, font_for(page_.font, dpi_));
    // Scrolled by moving the origin, not by re-wrapping: the text is laid out once and the
    // reader moves over it, so the last line is reachable exactly like the first.
    SetViewportOrgEx(dc, tip_padding_, tip_padding_ - tip_scroll_, nullptr);
    RECT cell{0, 0, bounds.right - 2 * tip_padding_, tip_content_height_};
    DrawTextW(dc, tip_text_.c_str(), -1, &cell, DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);
    SetViewportOrgEx(dc, 0, 0, nullptr);
    if (tip_scroll_max_ > 0) {
      // A track, so a clipped text is visibly clipped and not just truncated: the reader can
      // see there is more and that the wheel moves it.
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
      FillRect(dc, &track, static_cast<HBRUSH>(GetSysColorBrush(COLOR_SCROLLBAR)));
      FillRect(dc, &thumb, static_cast<HBRUSH>(GetSysColorBrush(COLOR_BTNSHADOW)));
    }
    SelectObject(dc, previous_font);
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
