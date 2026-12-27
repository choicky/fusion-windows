// R75/D093: isolated receiver and candidate-window gear checks.
//
// This check owns its own window class, its own version/user/session-scoped registered
// messages and its own tray bridge. It never starts or signals FusionTray.exe or
// FusionHost.exe, never touches the installed product's registry values and uses no
// production object names. The receiver only counts payload-free requests.

#include "fusion/backend.hpp"
#include "fusion/tray_settings_request.hpp"
#include "tsf/candidate_layout.hpp"
#include "tsf/candidate_view.hpp"
#include "tsf/service.hpp"

#include "candidate_window_layout_detail.hpp"

#include <windows.h>

#include <cstdio>
#include <string>

namespace {

int failures = 0;

struct Receiver {
  HWND hwnd = nullptr;
  UINT request_message = 0;
  UINT availability_message = 0;
  int requests = 0;
  bool payload_free = true;
};

Receiver g_receiver;

void (*g_settings_hook)(void *, std::uint64_t) = nullptr;
fusion::tsf::CandidateView *g_view = nullptr;
void *g_service_identity = reinterpret_cast<void *>(0x52533735);
std::uint64_t g_generation = 77;

LRESULT CALLBACK receiver_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == g_receiver.availability_message) {
    // The receiver window never interprets the availability message: readiness is owned by
    // the live window (a property), so the view must see the real state while the window is
    // still alive.
    return 0;
  }
  if (message == g_receiver.request_message) {
    if (!fusion::tray_settings::is_tray_ready(hwnd))
      return 0;
    ++g_receiver.requests;
    if (wparam != 0 || lparam != 0)
      g_receiver.payload_free = false;
    return 0;
  }
  if (message == WM_LBUTTONUP || message == WM_MOUSEACTIVATE)
    return 0;
  return DefWindowProcW(hwnd, message, wparam, lparam);
}

bool receiver_available(void *) {
  return g_receiver.hwnd != nullptr && IsWindow(g_receiver.hwnd) &&
         fusion::tray_settings::is_tray_ready(g_receiver.hwnd);
}

bool receiver_request(void *) {
  if (!receiver_available(nullptr))
    return false;
  return PostMessageW(g_receiver.hwnd, g_receiver.request_message, 0, 0) != FALSE;
}

fusion::tsf::CandidateView::TrayBridge bridge() {
  return fusion::tsf::CandidateView::TrayBridge{receiver_available, receiver_request, nullptr};
}

} // namespace

namespace fusion::tsf {

// Stand-ins for the TextService callback fence: a click that was not expected aborts rather
// than silently disappearing. The settings hook runs the isolated receiver's request.
void TextService::on_candidate_hit(void *, std::uint64_t, CandidateAction, std::int32_t) {
  std::fprintf(stderr, "candidate_settings_gear: a gear click retargeted a candidate\n");
  std::abort();
}
void TextService::note_layout_change(void *, std::uint64_t) {}
void TextService::place_candidate_from_anchor(void *, std::uint64_t) {}
void TextService::note_candidate_capacity(void *, std::uint64_t, int) {}
void TextService::on_candidate_settings_request(void *entry, std::uint64_t generation) {
  if (entry != g_service_identity || generation != g_generation) {
    std::fprintf(stderr, "candidate_settings_gear: stale settings entry\n");
    std::abort();
  }
  if (g_settings_hook != nullptr)
    g_settings_hook(entry, generation);
}

} // namespace fusion::tsf

namespace {

int center_x(const fusion::tsf::LayoutRect &rect) { return (rect.left + rect.right) / 2; }
int center_y(const fusion::tsf::LayoutRect &rect) { return (rect.top + rect.bottom) / 2; }

void pump(HWND hwnd, int rounds = 20) {
  MSG message{};
  for (int i = 0; i < rounds; ++i) {
    if (PeekMessageW(&message, hwnd, 0, 0, PM_REMOVE) != 0)
      DispatchMessageW(&message);
  }
}

void deliver_gear_click(fusion::tsf::CandidateView &view, const fusion::tsf::LayoutRect &gear) {
  const LPARAM point = MAKELPARAM(center_x(gear), center_y(gear));
  SendMessageW(view.window(), WM_LBUTTONDOWN, MK_LBUTTON, point);
  SendMessageW(view.window(), WM_LBUTTONUP, 0, point);
}

} // namespace

int main() {
  const std::wstring version_dir = fusion::tray_settings::version_dir_of(GetModuleHandleW(nullptr));
  const std::wstring scope = fusion::tray_settings::scope_suffix();
  CHECK(!version_dir.empty());
  CHECK(!scope.empty());
  g_receiver.request_message = fusion::tray_settings::request_message(version_dir, scope);
  g_receiver.availability_message =
      fusion::tray_settings::availability_message(version_dir, scope);
  CHECK(g_receiver.request_message != 0);
  CHECK(g_receiver.availability_message != 0);
  CHECK(g_receiver.request_message != g_receiver.availability_message);
  // The name is stable within this process and carries version, user, session and request
  // version exactly once.
  CHECK(g_receiver.request_message ==
        fusion::tray_settings::request_message(version_dir, scope));
  CHECK(fusion::tray_settings::request_message(version_dir + L"\\other", scope) !=
        g_receiver.request_message);
  CHECK(fusion::tray_settings::request_message(version_dir, scope + L"-other") !=
        g_receiver.request_message);

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = receiver_proc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"FusionR75IsolatedReceiver";
  if (RegisterClassExW(&wc) == 0) {
    std::fprintf(stderr, "candidate_settings_gear: receiver class registration failed\n");
    return 1;
  }
  g_receiver.hwnd = CreateWindowExW(0, wc.lpszClassName, L"FusionR75Receiver", WS_OVERLAPPED, 0,
                                    0, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  CHECK(g_receiver.hwnd != nullptr);
  if (g_receiver.hwnd == nullptr)
    return 1;
  CHECK(fusion::tray_settings::set_tray_ready(g_receiver.hwnd, true));
  CHECK(fusion::tray_settings::is_tray_ready(g_receiver.hwnd));

  fusion::tsf::CandidateView view;
  g_settings_hook = [](void *, std::uint64_t) {
    // Mirror TextService::on_candidate_settings_request: a failed request withdraws a stale
    // gear and its separator without retargeting the click to a candidate.
    if (!receiver_request(nullptr))
      g_view->refresh_visible(false);
  };
  g_view = &view;
  view.set_immersive_probe(false);
  view.set_tray_bridge(bridge());
  const bool created = view.ensure_created(reinterpret_cast<fusion::tsf::TextService *>(
                                               g_service_identity),
                                           g_service_identity, g_generation, nullptr, false);
  CHECK(created);
  if (!created)
    return 1;

  auto page = candidate_window_layout::detail::make_page(fusion::CandidateLayout::Horizontal, 5);
  page.has_prev = true;
  page.has_next = true;
  view.show(page, POINT{40, 40});
  CHECK(view.visible());
  CHECK(view.tray_available());
  const fusion::tsf::CandidatePanelLayout with_gear = view.layout();
  CHECK(!with_gear.gear.empty());
  CHECK(!with_gear.separator.empty());
  CHECK(!with_gear.prev_paint.empty());
  CHECK(!with_gear.next_paint.empty());
  // Headings, gaps and the separator have no action; the gear does.
  const auto gear_hit = fusion::tsf::hit_test_candidate_panel(
      with_gear, center_x(with_gear.gear), center_y(with_gear.gear));
  CHECK(gear_hit.has_value());
  CHECK(gear_hit->kind == fusion::tsf::PanelHit::Kind::Settings);
  const auto separator_hit = fusion::tsf::hit_test_candidate_panel(
      with_gear, center_x(with_gear.separator), center_y(with_gear.separator));
  CHECK(!separator_hit.has_value());

  // Readiness is owned by the live receiver window (D5/B2): removing it while the window
  // is still alive and broadcasting withdrawal must hide the gear, without hiding the
  // panel. The receiver itself does not interpret the message.
  CHECK(!view.layout().gear.empty());
  CHECK(fusion::tray_settings::set_tray_ready(g_receiver.hwnd, false));
  CHECK(IsWindow(g_receiver.hwnd));
  CHECK(!fusion::tray_settings::is_tray_ready(g_receiver.hwnd));
  CHECK(!receiver_request(nullptr));
  PostMessageW(HWND_BROADCAST, g_receiver.availability_message, 0, 0);
  pump(g_receiver.hwnd);
  pump(view.window());
  CHECK(IsWindow(g_receiver.hwnd));
  CHECK(view.layout().gear.empty());
  CHECK(view.layout().separator.empty());
  CHECK(view.visible());
  // Clicking where the gear was must not retarget to a candidate or send a request.
  deliver_gear_click(view, with_gear.gear);
  CHECK(g_receiver.requests == 0);

  CHECK(fusion::tray_settings::set_tray_ready(g_receiver.hwnd, true));
  PostMessageW(HWND_BROADCAST, g_receiver.availability_message, 1, 0);
  pump(g_receiver.hwnd);
  pump(view.window());
  CHECK(!view.layout().gear.empty());
  CHECK(!view.layout().separator.empty());
  const fusion::tsf::CandidatePanelLayout before_click = view.layout();
  deliver_gear_click(view, before_click.gear);
  pump(g_receiver.hwnd);
  CHECK(g_receiver.requests == 1);
  CHECK(g_receiver.payload_free);

  // Rapid repeat clicks stay separate payload-free requests.
  deliver_gear_click(view, before_click.gear);
  deliver_gear_click(view, before_click.gear);
  pump(g_receiver.hwnd, 10);
  CHECK(g_receiver.requests == 3);
  CHECK(g_receiver.payload_free);

  // A different version or scope never reaches this receiver.
  const UINT wrong_version = fusion::tray_settings::request_message(version_dir + L"\\old", scope);
  const UINT wrong_scope = fusion::tray_settings::request_message(version_dir, scope + L"-other");
  PostMessageW(g_receiver.hwnd, wrong_version, 0, 0);
  PostMessageW(g_receiver.hwnd, wrong_scope, 0, 0);
  pump(g_receiver.hwnd);
  CHECK(g_receiver.requests == 3);

  // B3: a press on the gear must never become another action. Withdraw the gear between
  // press and release; the controls move and the release lands on the next-page arrow.
  {
    auto vertical = candidate_window_layout::detail::make_page(fusion::CandidateLayout::Vertical, 5);
    vertical.has_prev = true;
    vertical.has_next = true;
    view.show(vertical, POINT{40, 40});
    pump(view.window());
    const fusion::tsf::CandidatePanelLayout pressed_layout = view.layout();
    const LPARAM old_gear_point =
        MAKELPARAM(center_x(pressed_layout.gear), center_y(pressed_layout.gear));
    SendMessageW(view.window(), WM_LBUTTONDOWN, MK_LBUTTON, old_gear_point);
    CHECK(fusion::tray_settings::set_tray_ready(g_receiver.hwnd, false));
    PostMessageW(HWND_BROADCAST, g_receiver.availability_message, 0, 0);
    pump(g_receiver.hwnd);
    pump(view.window());
    const auto moved = fusion::tsf::hit_test_candidate_panel(
        view.layout(), center_x(pressed_layout.gear), center_y(pressed_layout.gear));
    CHECK(moved.has_value() && moved->kind == fusion::tsf::PanelHit::Kind::PageNext);
    const int requests_before = g_receiver.requests;
    SendMessageW(view.window(), WM_LBUTTONUP, 0, old_gear_point);
    pump(view.window());
    CHECK(g_receiver.requests == requests_before);
    CHECK(view.visible());

    CHECK(fusion::tray_settings::set_tray_ready(g_receiver.hwnd, true));
    PostMessageW(HWND_BROADCAST, g_receiver.availability_message, 1, 0);
    pump(g_receiver.hwnd);
    pump(view.window());
    CHECK(!view.layout().gear.empty());
  }

  // B4: a Settings request that fails calls refresh_visible(false); if the layout changes
  // its geometry, the window must resize and place, not only repaint.
  {
    fusion::CandidatePage short_page;
    short_page.layout = fusion::CandidateLayout::Horizontal;
    short_page.cursor_index = 0;
    fusion::CandidateEntry entry;
    entry.text = "你";
    short_page.entries.push_back(entry);
    view.show(short_page, POINT{40, 40});
    const bool gear_shown = !view.layout().gear.empty();
    const int width_with_gear = view.layout().width;
    RECT window_with_gear{};
    GetWindowRect(view.window(), &window_with_gear);
    CHECK(gear_shown);
    // The receiver window stays alive; only its readiness is removed, and no availability
    // message is broadcast, so the view still shows the stale gear when clicked.
    CHECK(fusion::tray_settings::set_tray_ready(g_receiver.hwnd, false));
    const LPARAM gear_point =
        MAKELPARAM(center_x(view.layout().gear), center_y(view.layout().gear));
    SendMessageW(view.window(), WM_LBUTTONDOWN, MK_LBUTTON, gear_point);
    SendMessageW(view.window(), WM_LBUTTONUP, 0, gear_point);
    pump(view.window());
    CHECK(view.layout().gear.empty());
    CHECK(view.layout().width < width_with_gear);
    RECT resized{};
    GetWindowRect(view.window(), &resized);
    CHECK(static_cast<int>(resized.right - resized.left) == view.layout().width);
    CHECK(static_cast<int>(resized.bottom - resized.top) == view.layout().height);

    CHECK(fusion::tray_settings::set_tray_ready(g_receiver.hwnd, true));
    view.show(page, POINT{40, 40});
    pump(view.window());
    CHECK(!view.layout().gear.empty());
  }

  // Exit between draw and click: the stale click is consumed, the gear and separator are
  // withdrawn, and nothing is retargeted to a candidate.
  const fusion::tsf::CandidatePanelLayout before_exit = view.layout();
  DestroyWindow(g_receiver.hwnd);
  g_receiver.hwnd = nullptr;
  deliver_gear_click(view, before_exit.gear);
  CHECK(g_receiver.requests == 3);
  CHECK(view.layout().gear.empty());
  CHECK(view.layout().separator.empty());
  CHECK(view.visible());

  CHECK(fusion::tsf::CandidateView::production_tray_lookup_count() == 0);
  view.destroy();
  if (failures != 0) {
    std::fprintf(stderr, "candidate_settings_gear: %d check(s) failed\n", failures);
    return 1;
  }
  std::printf("PASS candidate_settings_gear\n");
  return 0;
}
