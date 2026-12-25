#include "tsf/candidate_view.hpp"

#include "tsf/candidate_view_internal.hpp"
#include "tsf/diag.hpp"
#include "tsf/semantic.hpp"
#include "tsf/service.hpp"

#include <windows.h>
#include <windowsx.h>

#include <algorithm>
#include <string>
#include <utility>

namespace fusion::tsf {
namespace detail = candidate_view_detail;

bool CandidateView::register_window_class() {
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.style = CS_DROPSHADOW;
  wc.lpfnWndProc = CandidateView::window_proc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
  wc.lpszClassName = detail::kWindowClassName;
  return RegisterClassExW(&wc) != 0;
}

CandidateView::~CandidateView() {
  destroy();
  if (font_ != nullptr && font_owned_) {
    DeleteObject(font_);
  }
  font_ = nullptr;
  font_owned_ = false;
}

bool CandidateView::ensure_created(TextService *service, void *entry, std::uint64_t generation,
                                   HWND owner, bool owner_from_view) {
  // A different owner, or an owner that is gone, means this window belongs to a relationship
  // that no longer exists. Recreate it under the owner the entry has now: an owned popup
  // follows its owner's lifetime, so reusing the old window would either tie the popup to a
  // closed window or leave it floating unowned again.
  if (hwnd_ != nullptr && (owner_ != owner || !IsWindow(hwnd_)))
    destroy();
  service_ = service;
  entry_ = entry;
  generation_ = generation;
  if (hwnd_ != nullptr)
    return true;
  // Registered exactly once per process: C++11 magic statics are thread-safe and
  // RegisterClassExW would fail on a duplicate name, so a second call is never made.
  static const bool registered = register_window_class();
  if (!registered)
    return false;
  // WS_EX_TOPMOST, and `owner` in the parent slot: for a WS_POPUP window that slot is the
  // owner, which is what makes the popup rise with the application window it describes
  // instead of sitting wherever the desktop put it (R49 step 4: the anchor resolved, the
  // window was placed, and the taskbar flyout still covered it).
  const HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
                                    detail::kWindowClassName, L"Fusion", WS_POPUP, 0, 0, 1, 1, owner,
                                    nullptr, GetModuleHandleW(nullptr), nullptr);
  if (hwnd == nullptr)
    return false;
  // GWLP_USERDATA carries the CandidateView for the static window procedure.
  SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
  hwnd_ = hwnd;
  owner_ = owner;
  owner_from_view_ = owner != nullptr && owner_from_view;
  return true;
}

HFONT CandidateView::font_for(const CandidateFont &requested, int dpi) {
  const std::string family = requested.family.empty() ? detail::kDefaultFamily : requested.family;
  const int size_pt = (std::min)(detail::kMaxSizePt,
                                 (std::max)(detail::kMinSizePt,
                                            requested.size_pt > 0 ? requested.size_pt
                                                                  : detail::kDefaultSizePt));
  if (font_ != nullptr && family == font_family_ && size_pt == font_size_pt_ &&
      dpi == font_dpi_) {
    return font_;
  }
  if (font_ != nullptr && font_owned_) {
    DeleteObject(font_);
  }
  font_ = nullptr;
  font_owned_ = false;
  // Points, not pixels: the same stored value has to mean the same physical size on any
  // monitor, so the conversion happens here against the DPI the popup is drawing at.
  const int height = -MulDiv(size_pt, dpi, 72);
  const std::wstring wide_family = detail::to_wide(family);
  font_ = CreateFontW(height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                      OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FF_DONTCARE,
                      wide_family.c_str());
  if (font_ != nullptr) {
    font_owned_ = true;
  } else {
    // GDI substitutes a missing family and font-links missing glyphs; this is the last
    // resort for a handle that could not be created at all.
    font_ = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    font_owned_ = false;
  }
  font_family_ = family;
  font_size_pt_ = size_pt;
  font_dpi_ = dpi;
  return font_;
}

bool CandidateView::resolve_target(POINT anchor) {
  if (display_reader_ != nullptr) {
    RECT work{};
    int dpi = 0;
    if (display_reader_(anchor, hwnd_, work, dpi) && dpi > 0) {
      work_area_ = work;
      dpi_ = dpi;
      return true;
    }
  }
  const HMONITOR monitor = MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST);
  MONITORINFO info{};
  info.cbSize = sizeof(info);
  if (GetMonitorInfoW(monitor, &info)) {
    work_area_ = info.rcWork;
  } else {
    work_area_ = RECT{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
  }
  dpi_ = static_cast<int>(detail::dpi_for_monitor(monitor));
  return false;
}

void CandidateView::show(const CandidatePage &page, POINT anchor) {
  if (page.panel_empty()) {
    hide();
    return;
  }
  if (hwnd_ == nullptr)
    return;
  const bool was_visible = visible();
  cancel_tip_close();
  page_ = page;
  anchor_ = anchor;
  // Geometry follows the display the caret is on, every time: a page that reopens on
  // another monitor must be measured again, not detail::scaled from the previous one.
  const bool display_seamed = resolve_target(anchor);
  reflow();
  tracking_leave_ = false;
  place_and_paint();

  // The window's own DPI is the authority for how big a point is here. On a mixed-DPI
  // desktop the caret can be reported in one monitor's coordinates while the popup lands
  // on another, and drawing with the wrong factor is exactly the "text too big / too
  // small on the second screen" defect. One bounded correction, not a loop.
  const int actual = display_seamed ? dpi_ : static_cast<int>(detail::dpi_for_window(hwnd_));
  if (actual > 0 && actual != dpi_ && !in_dpi_change_) {
    in_dpi_change_ = true;
    dpi_ = actual;
    reflow();
    place_and_paint();
    in_dpi_change_ = false;
  }

  announce_shown(was_visible);
  note_shown();

  // The keyboard case: a highlighted candidate too long for its cell is offered in full
  // without the pointer having to find it. The pointer case replaces this on hover.
  update_tip(page_.cursor_index >= 0 && layout_.slot_clipped(static_cast<std::size_t>(
                                            page_.cursor_index))
                     ? page_.cursor_index
                     : -1);
  // The completed measurement is the last word on this context's row capacity, whichever
  // presentation path (normal show, DPI refresh or posted placement) produced it.
  if (service_ != nullptr)
    service_->note_candidate_capacity(entry_, generation_, layout_.row_capacity);
}

void CandidateView::reflow() {
  if (hwnd_ == nullptr)
    return;
  HDC dc = GetDC(hwnd_);
  HGDIOBJ previous_font = nullptr;
  if (dc != nullptr) {
    previous_font = SelectObject(dc, font_for(page_.font, dpi_));
    TEXTMETRICW metrics{};
    if (GetTextMetricsW(dc, &metrics) && metrics.tmHeight > 0)
      line_height_ = metrics.tmHeight;
  }
  // Measurement and drawing share this one font and these one metrics, so a slot is
  // sized for the text that will be drawn into it.
  const auto measure = [&](const std::string &utf8) {
    const std::wstring text = detail::to_wide(utf8);
    if (dc == nullptr)
      return 12 * static_cast<int>(text.size());
    SIZE extent{};
    GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &extent);
    return static_cast<int>(extent.cx);
  };
  // Both budgets come from the same work area, and the layout divides them before it
  // places anything: the panel is inside them by construction rather than by clamping.
  LayoutLimits limits;
  limits.max_width = static_cast<int>(work_area_.right - work_area_.left);
  limits.max_height = static_cast<int>(work_area_.bottom - work_area_.top);
  layout_ = layout_candidate_panel(page_, measure, layout_metrics_for(line_height_, dpi_), limits);
  if (previous_font != nullptr)
    SelectObject(dc, previous_font);
  if (dc != nullptr)
    ReleaseDC(hwnd_, dc);
}

void CandidateView::hide() {
  cancel_tip_close();
  const bool was_visible = visible();
  if (hwnd_ != nullptr && IsWindowVisible(hwnd_))
    ShowWindow(hwnd_, SW_HIDE);
  update_tip(-1);
  if (was_visible)
    announce_hidden();
  // A dismissed page is no longer a candidate for any later notification: the visibility
  // question is answered by the live window, never by cached content or hit geometry.
  page_ = CandidatePage{};
  layout_ = CandidatePanelLayout{};
}

void CandidateView::destroy() {
  cancel_tip_close();
  destroy_tip();
  if (hwnd_ != nullptr) {
    const HWND hwnd = hwnd_;
    hwnd_ = nullptr; // WM_NCDESTROY clears the pointer too; guard re-entry.
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
    DestroyWindow(hwnd);
  }
  owner_ = nullptr;
  owner_from_view_ = false;
  service_ = nullptr;
  entry_ = nullptr;
}

void CandidateView::request_reposition() {
  if (hwnd_ == nullptr)
    return;
  // Posted, not sent: the caller may be inside an edit session, and the window move is not
  // text work. It runs on this thread's message loop, after the session has returned.
  PostMessageW(hwnd_, reposition_message, 0, 0);
}

void CandidateView::announce_shown(bool was_visible) {
  if (hwnd_ == nullptr)
    return;
  // EVENT_OBJECT_IME_CHANGE is what an already-visible surface that just moved or resized
  // reports; SHOW is for the surface appearing. A client that tracks the candidate window by
  // accessibility events only learns about it from these.
  NotifyWinEvent(was_visible ? EVENT_OBJECT_IME_CHANGE : EVENT_OBJECT_IME_SHOW, hwnd_, OBJID_CLIENT,
                 INDEXID_OBJECT);
}

void CandidateView::announce_hidden() {
  if (hwnd_ == nullptr)
    return;
  NotifyWinEvent(EVENT_OBJECT_IME_HIDE, hwnd_, OBJID_CLIENT, INDEXID_OBJECT);
}

void CandidateView::note_shown() {
  if (hwnd_ == nullptr)
    return;
  RECT rect{};
  GetWindowRect(hwnd_, &rect);
  // Recorded, never decided on: no behaviour in this surface depends on immersive mode, and
  // the flag is here so a field report can say which mode the thread was in.
  int immersive = -1; // no service (an isolated check) means no thread manager to ask
  if (service_ != nullptr) {
    ITfThreadMgr *tim = service_->thread_mgr();
    ITfThreadMgrEx *tim_ex = nullptr;
    if (tim != nullptr &&
        SUCCEEDED(tim->QueryInterface(IID_ITfThreadMgrEx, reinterpret_cast<void **>(&tim_ex))) &&
        tim_ex != nullptr) {
      DWORD flags = 0;
      immersive =
          SUCCEEDED(tim_ex->GetActiveFlags(&flags)) && (flags & TF_TMF_IMMERSIVEMODE) != 0 ? 1 : 0;
      tim_ex->Release();
    }
  }
  // Three answers, not two: `view` is the application window the context reported, `focus`
  // is the thread's focus window standing in for it, and `none` is a page shown with no
  // owner at all — the application reported no window and this thread has no focus to fall
  // back to. That page is still shown (unowned but topmost): losing the owner is not a
  // reason to lose the candidates, and the line says which case a report is looking at.
  const char *owner_source =
      owner_ == nullptr ? "none" : (owner_from_view_ ? "view" : "focus");
  diag::diagf("CANDIDATE_VIEW",
        "shown owner=%p owner-source=%s rect=%ld,%ld,%ld,%ld topmost=1 immersive=%d",
        static_cast<void *>(owner_), owner_source, rect.left, rect.top, rect.right, rect.bottom,
        immersive);
}

void CandidateView::place_and_paint() {
  if (hwnd_ == nullptr)
    return;
  const int width = layout_.width;
  const int height = layout_.height;
  const int gap = detail::scaled(2, dpi_);
  int x = anchor_.x;
  int y = anchor_.y + gap;
  if (work_area_.right > work_area_.left && work_area_.bottom > work_area_.top) {
    // Work-area bounds, not "wherever the caret is": a page placed near the right or
    // bottom edge has to stay reachable instead of hanging off the screen.
    if (x + width > work_area_.right)
      x = (std::max)(work_area_.left, work_area_.right - width);
    if (x < work_area_.left)
      x = work_area_.left;
    if (y + height > work_area_.bottom) {
      const int above = anchor_.y - height - gap;
      y = above >= work_area_.top ? above : (std::max)(work_area_.top, work_area_.bottom - height);
    }
    if (y < work_area_.top)
      y = work_area_.top;
  }
  // HWND_TOPMOST, not HWND_TOP: TOP only puts the popup above the windows of its own
  // thread, and the surface that covers a candidate list is usually somebody else's — the
  // taskbar flyout in R49 step 4. The window is created topmost for the same reason; this
  // is what keeps it there across a re-place.
  SetWindowPos(hwnd_, HWND_TOPMOST, x, y, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  relayout_and_paint();
}
LRESULT CALLBACK CandidateView::window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  auto *self = reinterpret_cast<CandidateView *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (self == nullptr)
    return DefWindowProcW(hwnd, message, wparam, lparam);
  return self->on_message(message, wparam, lparam);
}

LRESULT CandidateView::on_message(UINT message, WPARAM wparam, LPARAM lparam) {
  switch (message) {
  case WM_PAINT: {
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(hwnd_, &ps);
    draw(dc);
    EndPaint(hwnd_, &ps);
    return 0;
  }
  case WM_ERASEBKGND:
    return 1; // fully painted in WM_PAINT
  case WM_DPICHANGED: {
    // The popup was moved (or the display's scale changed) under it: measure again for the
    // new DPI from the same anchor instead of scaling the previous geometry, which would
    // double-scale the margins and leave the text at the old size. SetWindowPos inside this
    // path can raise another WM_DPICHANGED; the guard makes the correction happen once.
    // Only the window that is live on screen reflows: a notification never revives a page
    // that was hidden or one that is still waiting for its first anchor.
    if (!in_dpi_change_ && visible() && !page_.panel_empty())
      show(page_, anchor_);
    return 0;
  }
  case WM_MOUSEMOVE: {
    POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
    int action = 0;
    std::int32_t index = -1;
    const bool over_slot = hit_test(point, action, index) &&
                           static_cast<CandidateAction>(action) == CandidateAction::Select;
    // The pointer is on the candidates again: any pending close is moot, and the slot under
    // it decides what is shown.
    cancel_tip_close();
    update_tip(over_slot ? index : -1);
    if (!tracking_leave_) {
      TRACKMOUSEEVENT track{};
      track.cbSize = sizeof(track);
      track.dwFlags = TME_LEAVE;
      track.hwndTrack = hwnd_;
      tracking_leave_ = TrackMouseEvent(&track) != 0;
    }
    return 0;
  }
  case WM_MOUSELEAVE:
    tracking_leave_ = false;
    // Leaving the panel is not the same as leaving the reading surface. A full-text box is
    // normally placed in the free band beside the panel, with a gap, so the pointer that
    // goes to read it has to cross space that belongs to neither window. Closing here would
    // take the box away exactly when the pointer was on its way into it, which is why the
    // close is deferred: the cursor's position at the end of the delay decides.
    if (tip_hwnd_ != nullptr && IsWindowVisible(tip_hwnd_)) {
      arm_tip_close();
      return 0;
    }
    update_tip(page_.cursor_index);
    return 0;
  case WM_TIMER:
    if (wparam == tip_close_timer_id) {
      on_tip_close_timer();
      return 0;
    }
    return DefWindowProcW(hwnd_, message, wparam, lparam);
  case reposition_message:
    // A layout notification resolved this context's anchor again and left the window move
    // for the message loop. The service re-validates the entry identity first, so a context
    // that went away between the probe and here is not moved.
    if (service_ != nullptr)
      service_->place_candidate_from_anchor(entry_, generation_);
    return 0;
  case WM_LBUTTONUP: {
    POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
    int action = 0;
    std::int32_t index = -1;
    if (service_ != nullptr && hit_test(point, action, index)) {
      if (index >= 0)
        diag::event("CANDIDATE_HIT", std::to_string(index).c_str());
      service_->on_candidate_hit(entry_, generation_, static_cast<CandidateAction>(action), index);
    }
    return 0;
  }
  // A click must never activate the popup. WS_EX_NOACTIVATE alone does not stop
  // DefWindowProc from answering MA_ACTIVATE / PA_ACTIVATE: the popup then takes
  // activation and focus from the application, which ends the composition and
  // hides the popup before the button-up that selects arrives (observed in
  // Notepad, a pointer-input process, for both physical and injected clicks:
  // the request came as WM_MOUSEACTIVATE). WM_POINTERACTIVATE is the same
  // request for pointer-input activation and gets the same answer.
  case WM_MOUSEACTIVATE:
    return MA_NOACTIVATE;
  case WM_POINTERACTIVATE:
    return PA_NOACTIVATE;
  case WM_NCHITTEST:
    return HTCLIENT; // whole popup clickable, no resize border
  case WM_NCDESTROY:
    // The window is gone, and so is the relationship it was built on. This is also how a
    // destroyed owner reaches the popup: Windows destroys an owned window with its owner,
    // so the entry's next show finds no window here and makes one under the owner it has
    // now. Clearing the user data only at the very end (WM_DESTROY would be soon enough to
    // route the rest of this destruction through DefWindowProc) is what lets this handler
    // run at all.
    //
    // The message then goes on to DefWindowProcW, which is what tears down the rest of the
    // system's own NCDESTROY work — the window's properties, its menu and scroll bars, and
    // the thread's window list entry. Answering 0 here would skip all of it and leave the
    // system half-way through destroying a window.
    {
      const HWND dying = hwnd_;
      hwnd_ = nullptr;
      owner_ = nullptr;
      owner_from_view_ = false;
      if (dying == nullptr)
        return 0;
      SetWindowLongPtrW(dying, GWLP_USERDATA, 0);
      return DefWindowProcW(dying, message, wparam, lparam);
    }
  default:
    return DefWindowProcW(hwnd_, message, wparam, lparam);
  }
}

bool CandidateView::hit_test(POINT client, int &action, std::int32_t &index) const {
  const auto hit = hit_test_candidate_panel(layout_, client.x, client.y);
  if (!hit)
    return false;
  switch (hit->kind) {
  case PanelHit::Kind::PagePrev:
    action = static_cast<int>(CandidateAction::PagePrev);
    break;
  case PanelHit::Kind::PageNext:
    action = static_cast<int>(CandidateAction::PageNext);
    break;
  case PanelHit::Kind::Select:
    action = static_cast<int>(CandidateAction::Select);
    break;
  }
  index = hit->index;
  return true;
}

void CandidateView::relayout_and_paint() {
  if (hwnd_ != nullptr)
    InvalidateRect(hwnd_, nullptr, TRUE);
}
} // namespace fusion::tsf
