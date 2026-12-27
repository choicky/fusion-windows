#include "tsf/candidate_view.hpp"

#include "fusion/tray_settings_request.hpp"
#include "tsf/candidate_view_internal.hpp"
#include "tsf/diag.hpp"
#include "tsf/semantic.hpp"
#include "tsf/service.hpp"

#include <windows.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <utility>

namespace fusion::tsf {
namespace detail = candidate_view_detail;

namespace {

std::atomic<unsigned> g_production_tray_lookups{0};
CandidateView::TrayBridge g_default_tray_bridge{};
bool g_default_tray_bridge_installed = false;

// Verify that a candidate window belongs to the exact installed FusionTray for this
// version, user and session. Neither the class name nor the singleton mutex alone proves
// compatibility; an old or foreign tray must never receive the Settings request. Readiness
// belongs to the live tray window and is required in addition to identity, so an exiting
// tray or a pending session end is never mistaken for an available one.
bool verify_tray_window(HWND window, const std::wstring &expected_executable) {
  if (window == nullptr || !IsWindow(window) || !tray_settings::is_tray_ready(window))
    return false;
  DWORD session = 0;
  if (ProcessIdToSessionId(GetCurrentProcessId(), &session) == 0)
    return false;
  DWORD pid = 0;
  GetWindowThreadProcessId(window, &pid);
  if (pid == 0)
    return false;
  DWORD tray_session = 0;
  if (ProcessIdToSessionId(pid, &tray_session) == 0 || tray_session != session)
    return false;
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (process == nullptr)
    return false;
  wchar_t path[MAX_PATH * 4] = {};
  DWORD size = static_cast<DWORD>(std::size(path));
  std::wstring image;
  if (QueryFullProcessImageNameW(process, 0, path, &size) != 0)
    image.assign(path, size);
  HANDLE token = nullptr;
  std::wstring sid;
  if (OpenProcessToken(process, TOKEN_QUERY, &token)) {
    sid = tray_settings::token_user_sid(token);
    CloseHandle(token);
  }
  CloseHandle(process);
  if (image.empty() || sid.empty())
    return false;
  if (CompareStringOrdinal(image.c_str(), static_cast<int>(image.size()),
                           expected_executable.c_str(),
                           static_cast<int>(expected_executable.size()), TRUE) != CSTR_EQUAL)
    return false;
  // The current process's SID (a packaged client gets its own AppContainer SID and cannot
  // open the tray process, so it sees no gear without any new grant).
  HANDLE self = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &self))
    return false;
  const std::wstring self_sid = tray_settings::token_user_sid(self);
  CloseHandle(self);
  return !self_sid.empty() && sid == self_sid;
}

} // namespace

// The version directory of this TIP DLL (not the host application's executable).
std::wstring tip_version_dir() {
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                              GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(&CandidateView::production_tray_available),
                          &module))
    return {};
  return tray_settings::version_dir_of(module);
}

CandidateView::TrayBridge CandidateView::no_tray_bridge() { return TrayBridge{}; }

void CandidateView::set_default_tray_bridge(TrayBridge bridge) {
  g_default_tray_bridge = bridge;
  g_default_tray_bridge_installed = true;
}

unsigned CandidateView::production_tray_lookup_count() {
  return g_production_tray_lookups.load();
}

bool CandidateView::request_settings() {
  if (tray_bridge_explicit_) {
    return tray_bridge_.request != nullptr ? tray_bridge_.request(tray_bridge_.context) : false;
  }
  if (g_default_tray_bridge_installed) {
    return g_default_tray_bridge.request != nullptr
               ? g_default_tray_bridge.request(g_default_tray_bridge.context)
               : false;
  }
  return production_request_settings();
}

bool CandidateView::production_tray_available() {
  ++g_production_tray_lookups;
  const std::wstring version_dir = tip_version_dir();
  if (version_dir.empty())
    return false;
  return verify_tray_window(FindWindowW(tray_settings::kTrayWindowClass, nullptr),
                            version_dir + L"\\bin\\FusionTray.exe");
}

bool CandidateView::production_request_settings() {
  ++g_production_tray_lookups;
  const std::wstring version_dir = tip_version_dir();
  if (version_dir.empty())
    return false;
  const HWND tray = FindWindowW(tray_settings::kTrayWindowClass, nullptr);
  if (!verify_tray_window(tray, version_dir + L"\\bin\\FusionTray.exe"))
    return false;
  const UINT message = tray_settings::request_message(version_dir, tray_settings::scope_suffix());
  if (message == 0)
    return false;
  return PostMessageW(tray, message, 0, 0) != FALSE;
}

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
  if (index_font_ != nullptr && index_font_owned_) {
    DeleteObject(index_font_);
  }
  index_font_ = nullptr;
  index_font_owned_ = false;
  index_font_family_.clear();
  index_font_size_pt_ = 0;
  index_font_dpi_ = 0;
  delete shape_cache_;
  shape_cache_ = nullptr;
}

bool CandidateView::ensure_created(TextService *service, void *entry, std::uint64_t generation,
                                   HWND owner, bool owner_from_view) {
  // A different owner, or an owner that is gone, means this window belongs to a relationship
  // that no longer exists. Recreate it under the owner the entry has now: an owned popup
  // follows its owner's lifetime, so reusing the old window would either tie the popup to a
  // closed window or leave it floating unowned again.
  // A second change can arrive between the probe and its posted owner switch.
  const bool follow = layout_requested_ && entry == entry_ && generation == generation_;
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
  if (follow) {
    layout_timer_armed_ = SetTimer(hwnd_, layout_timer_id, USER_TIMER_MINIMUM, nullptr) != 0;
    layout_requested_ = layout_timer_armed_;
  }
  refresh_palette();
  apply_window_effects();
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

HFONT CandidateView::index_font_for(const CandidateFont &requested, int dpi) {
  const std::string family = requested.family.empty() ? detail::kDefaultFamily : requested.family;
  const int size_pt = (std::min)(detail::kMaxSizePt,
                                 (std::max)(detail::kMinSizePt,
                                            requested.size_pt > 0 ? requested.size_pt
                                                                  : detail::kDefaultSizePt));
  if (index_font_ != nullptr && family == index_font_family_ &&
      size_pt == index_font_size_pt_ && dpi == index_font_dpi_) {
    return index_font_;
  }
  if (index_font_ != nullptr && index_font_owned_) {
    DeleteObject(index_font_);
  }
  index_font_ = nullptr;
  index_font_owned_ = false;
  // The index is derived from the user's own font at kIndexScalePercent; the user's
  // candidate font is never shrunk to fit.
  const int index_height = -(MulDiv(size_pt * kIndexScalePercent, dpi, 7200));
  const std::wstring wide_family = detail::to_wide(family);
  index_font_ = CreateFontW(index_height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                            CLEARTYPE_QUALITY, FF_DONTCARE, wide_family.c_str());
  if (index_font_ != nullptr) {
    index_font_owned_ = true;
  } else {
    index_font_ = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    index_font_owned_ = false;
  }
  index_font_family_ = family;
  index_font_size_pt_ = size_pt;
  index_font_dpi_ = dpi;
  return index_font_;
}

LayoutMeasure CandidateView::layout_measure(HDC dc) const {
  // Measurement selects the exact handle each run is drawn with, then restores the
  // caller's font. Selecting fonts at the call site made the running result depend on
  // whichever font happened to be current there.
  const auto measure_with = [dc](HFONT font, const std::string &utf8, int fallback_per_char, bool candidate = false) {
    const std::wstring text = detail::to_wide(utf8);
    if (dc == nullptr)
      return fallback_per_char * static_cast<int>(text.size());
    const HGDIOBJ previous = SelectObject(dc, font != nullptr ? font : GetStockObject(DEFAULT_GUI_FONT));
    SIZE extent{};
    if (candidate)
      extent.cx = CandidateEmoji::width(dc, text);
    else
      GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &extent);
    if (previous != nullptr)
      SelectObject(dc, previous);
    return static_cast<int>(extent.cx);
  };
  LayoutMeasure measure;
  const HFONT body_font = font_;
  const HFONT index_font = index_font_;
  measure.text = [measure_with, body_font](const std::string &utf8) {
    return measure_with(body_font, utf8, 12, true);
  };
  measure.auxiliary = [measure_with, body_font](const std::string &utf8) {
    return measure_with(body_font, utf8, 12);
  };
  measure.index = [measure_with, index_font](const std::string &utf8) {
    return measure_with(index_font, utf8, 10);
  };
  measure.gap = measure.index(" ");
  return measure;
}

void CandidateView::refresh_palette() {
  palette_ = appearance_override_ ? build_candidate_palette(*appearance_override_)
                                  : resolve_candidate_palette();
}

bool CandidateView::check_tray_availability() {
  if (tray_bridge_explicit_) {
    tray_available_ = tray_bridge_.available != nullptr
                          ? tray_bridge_.available(tray_bridge_.context)
                          : false;
    return tray_available_;
  }
  if (g_default_tray_bridge_installed) {
    tray_available_ = g_default_tray_bridge.available != nullptr
                          ? g_default_tray_bridge.available(g_default_tray_bridge.context)
                          : false;
    return tray_available_;
  }
  tray_available_ = production_tray_available();
  return tray_available_;
}

void CandidateView::apply_window_effects() {
  if (hwnd_ == nullptr)
    return;
  // Rounded corners on Windows 11 only; High Contrast suppresses decorative shadow and
  // transparency. GCL_STYLE changes only this popup's own window class, never the host's
  // process-wide appearance state. The dwmapi lookup is resolved per call: a failed lookup
  // must not be cached for the life of the process.
  const auto resolve_applier = [this]() -> DwmAttributeApplier {
    if (dwm_applier_ != nullptr)
      return dwm_applier_;
    const HMODULE dwm = GetModuleHandleW(L"dwmapi.dll");
    return dwm != nullptr
               ? reinterpret_cast<DwmAttributeApplier>(GetProcAddress(dwm, "DwmSetWindowAttribute"))
               : nullptr;
  };
  const auto apply_rounding = [&](HWND target, bool &applied) {
    applied = false;
    if (target == nullptr)
      return;
    const DwmAttributeApplier set_attribute = resolve_applier();
    if (set_attribute == nullptr)
      return;
    const DWORD preference = palette_.rounded ? 2 /* DWMWCP_ROUND */ : 1 /* DWMWCP_DONOTROUND */;
    const HRESULT result =
        set_attribute(target, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &preference,
                      sizeof(preference));
    applied = palette_.rounded && SUCCEEDED(result);
    // X3: suppress DWM's own grey border on rounded windows so it does not draw on top of our
    // 1 px outline; restore the system default border otherwise and in High Contrast (where
    // palette_.rounded is false and applied is therefore false). Failures are ignored and
    // our own outline is still drawn.
    const DWORD border_color = applied ? 0xFFFFFFFEul /* DWMWA_COLOR_NONE */
                                       : 0xFFFFFFFFul /* DWMWA_COLOR_DEFAULT */;
    set_attribute(target, 34 /* DWMWA_BORDER_COLOR */, &border_color, sizeof(border_color));
  };
  apply_rounding(hwnd_, hwnd_rounded_);
  if (tip_hwnd_ != nullptr)
    apply_rounding(tip_hwnd_, tip_rounded_);
  else
    tip_rounded_ = false;
  SetClassLongPtrW(hwnd_, GCL_STYLE, palette_.shadow ? CS_DROPSHADOW : 0);
  if (tip_hwnd_ != nullptr)
    SetClassLongPtrW(tip_hwnd_, GCL_STYLE, palette_.shadow ? CS_DROPSHADOW : 0);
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
  // another monitor must be measured again, not scaled from the previous one.
  const bool display_seamed = resolve_target(anchor);
  refresh_palette();
  check_tray_availability();
  apply_window_effects();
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
  index_font_for(page_.font, dpi_);
  if (dc != nullptr) {
    previous_font = SelectObject(dc, font_for(page_.font, dpi_));
    TEXTMETRICW metrics{};
    if (GetTextMetricsW(dc, &metrics)) {
      if (metrics.tmHeight > 0)
        line_height_ = metrics.tmHeight;
      if (metrics.tmAscent > 0)
        body_ascent_ = metrics.tmAscent;
    }
    HGDIOBJ previous_index = SelectObject(dc, index_font_);
    TEXTMETRICW index_metrics{};
    if (GetTextMetricsW(dc, &index_metrics) && index_metrics.tmAscent > 0)
      index_ascent_ = index_metrics.tmAscent;
    if (previous_index != nullptr)
      SelectObject(dc, previous_index);
  }
  if (dc != nullptr && previous_font != nullptr)
    SelectObject(dc, previous_font);
  // Measurement and drawing share these one fonts and these one metrics, so a slot is
  // sized for the text that will be drawn into it.
  const auto measure = layout_measure(dc);
  // Both budgets come from the same work area, and the layout divides them before it
  // places anything: the panel is inside them by construction rather than by clamping.
  LayoutLimits limits;
  limits.max_width = static_cast<int>(work_area_.right - work_area_.left);
  limits.max_height = static_cast<int>(work_area_.bottom - work_area_.top);
  LayoutMetrics metrics = layout_metrics_for(line_height_, dpi_);
  metrics.allow_settings = tray_available_;
  layout_ = layout_candidate_panel(page_, measure, metrics, limits);
  if (dc != nullptr)
    ReleaseDC(hwnd_, dc);
}

void CandidateView::refresh_visible(bool allow_move) {
  // Theme, accent, High Contrast, display, work area and tray availability all arrive here.
  // A hidden or deferred page never reappears because of a notification.
  (void)allow_move;
  if (!visible() || page_.panel_empty())
    return;
  const int old_width = layout_.width;
  const int old_height = layout_.height;
  const int old_capacity = layout_.row_capacity;
  const RECT old_work = work_area_;
  const bool was_deferred = tray_available_;
  refresh_palette();
  check_tray_availability();
  apply_window_effects();
  resolve_target(anchor_);
  reflow();
  // A visible reflow caused by DPI, display, work area or tray availability is still a
  // completed measurement: the next existing key or candidate action uses this capacity.
  if (service_ != nullptr && layout_.row_capacity != old_capacity)
    service_->note_candidate_capacity(entry_, generation_, layout_.row_capacity);
  // Any geometry or work-area change must resize and place the window: a panel whose own
  // width and height happen not to change can still sit outside a shrunken work area or
  // under a moved taskbar. A colour-only refresh leaves position and size alone.
  const bool work_changed = old_work.left != work_area_.left || old_work.top != work_area_.top ||
                            old_work.right != work_area_.right ||
                            old_work.bottom != work_area_.bottom;
  if (layout_.width != old_width || layout_.height != old_height || work_changed)
    place_and_paint();
  else
    relayout_and_paint();
  if (tip_index_ >= 0 || was_deferred != tray_available_ || tip_hwnd_ != nullptr)
    update_tip(tip_index_);
}

// Admit the leading edge immediately. While an application is answering probes with
// notifications, one low-priority timer samples the latest layout after input and paint.
// Never restart the timer on each notification: continuous scrolling must make progress.
bool CandidateView::admit_layout_probe() {
  if (!hwnd_)
    return false;
  if (layout_timer_armed_) {
    layout_requested_ = true;
    return false;
  }
  // Arm before calling the store. Even a slow grant followed immediately by another
  // notification must give the queue a chance to dispatch paint and input first.
  // The store fixture delivered over 1,000 grants in 300 ms and starved WM_PAINT.
  // Budget at most 50 admissions per second per popup while following scroll and resize.
  constexpr UINT interval = 20;
  const auto now = GetTickCount64();
  const bool early = now < next_layout_probe_;
  const UINT delay = early ? static_cast<UINT>(next_layout_probe_ - now) : interval;
  layout_timer_armed_ = SetTimer(hwnd_, layout_timer_id, delay, nullptr) != 0;
  layout_requested_ = early;
  if (early)
    return false;
  next_layout_probe_ = now + interval;
  return true;
}

void CandidateView::cancel_layout_timer() {
  if (layout_timer_armed_ && hwnd_)
    KillTimer(hwnd_, layout_timer_id);
  layout_timer_armed_ = false;
  layout_requested_ = false;
}

void CandidateView::hide() {
  cancel_layout_timer();
  cancel_tip_close();
  const bool was_visible = visible();
  if (hwnd_ != nullptr && IsWindowVisible(hwnd_))
    ShowWindow(hwnd_, SW_HIDE);
  update_tip(-1);
  if (was_visible)
    announce_hidden();
  // A dismissed page is no longer a candidate for any later notification: the visibility
  // question is answered by the live window, never by cached content or hit geometry.
  press_recorded_ = false;
  page_ = CandidatePage{};
  layout_ = CandidatePanelLayout{};
}

void CandidateView::destroy() {
  cancel_layout_timer();
  emoji_.reset();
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
  press_recorded_ = false;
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
  if (service_ != nullptr && probe_immersive_) {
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
      // Prefer opening above the anchor when that band is wholly inside the work area; an
      // anchor outside a shrunken work area can make "above" land outside too.
      if (above >= work_area_.top && above + height <= work_area_.bottom)
        y = above;
      else
        y = (std::max)(work_area_.top, work_area_.bottom - height);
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
  case WM_DISPLAYCHANGE:
  case WM_THEMECHANGED:
  case WM_SYSCOLORCHANGE:
  case WM_SETTINGCHANGE:
    refresh_visible(true);
    return 0;
  case WM_MOUSEMOVE: {
    POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
    PanelHit hit{};
    const bool over_slot = hit_test(point, hit) && hit.kind == PanelHit::Kind::Select;
    // The pointer is on the candidates again: any pending close is moot, and the slot under
    // it decides what is shown.
    cancel_tip_close();
    update_tip(over_slot ? hit.index : -1);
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
    if (wparam == layout_timer_id) {
      if (layout_timer_armed_) {
        const bool requested = layout_requested_;
        cancel_layout_timer();
        if (requested && service_)
          service_->note_layout_change(entry_, generation_);
      }
      return 0;
    }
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
  case WM_LBUTTONDOWN: {
    POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
    PanelHit hit{};
    press_recorded_ = hit_test(point, hit);
    if (press_recorded_)
      press_target_ = hit;
    return 0;
  }
  case WM_LBUTTONUP: {
    POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
    PanelHit hit{};
    const bool has_hit = hit_test(point, hit);
    const bool gear_pressed =
        press_recorded_ && press_target_.kind == PanelHit::Kind::Settings;
    press_recorded_ = false;
    if (gear_pressed) {
      // A press on the gear acts only when the release is also on the gear. If the gear
      // disappeared or the controls moved between press and release, the release must not
      // become a candidate or pager action.
      if (has_hit && hit.kind == PanelHit::Kind::Settings && service_ != nullptr)
        service_->on_candidate_settings_request(entry_, generation_);
      return 0;
    }
    if (service_ != nullptr && has_hit) {
      if (hit.kind == PanelHit::Kind::Settings) {
        // The gear bypasses candidate dispatch entirely: it only asks a compatible live
        // tray for its existing Settings action, and never retargets to a candidate.
        service_->on_candidate_settings_request(entry_, generation_);
      } else {
        if (hit.index >= 0)
          diag::event("CANDIDATE_HIT", std::to_string(hit.index).c_str());
        const CandidateAction action = hit.kind == PanelHit::Kind::PagePrev
                                           ? CandidateAction::PagePrev
                                           : hit.kind == PanelHit::Kind::PageNext
                                                 ? CandidateAction::PageNext
                                                 : CandidateAction::Select;
        service_->on_candidate_hit(entry_, generation_, action, hit.index);
      }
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
      cancel_layout_timer();
      const HWND dying = hwnd_;
      hwnd_ = nullptr;
      owner_ = nullptr;
      owner_from_view_ = false;
      if (dying == nullptr)
        return 0;
      SetWindowLongPtrW(dying, GWLP_USERDATA, 0);
      return DefWindowProcW(dying, message, wparam, lparam);
    }
  default: {
    // The tray publishes availability changes with a private registered message carrying
    // this installation version, user and session. Only visible pages refresh.
    static const UINT availability =
        tray_settings::availability_message(tip_version_dir(), tray_settings::scope_suffix());
    if (availability != 0 && message == availability) {
      refresh_visible(true);
      return 0;
    }
    return DefWindowProcW(hwnd_, message, wparam, lparam);
  }
  }
}

bool CandidateView::hit_test(POINT client, PanelHit &hit) const {
  const auto found = hit_test_candidate_panel(layout_, client.x, client.y);
  if (!found)
    return false;
  hit = *found;
  return true;
}

void CandidateView::relayout_and_paint() {
  if (hwnd_ != nullptr)
    InvalidateRect(hwnd_, nullptr, TRUE);
}
} // namespace fusion::tsf
