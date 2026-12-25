// R75: candidate presentation transitions through the real TSF service.
//
// These cases drive the production TextService, CandidateView and SemanticController against
// test-owned windows and a recording/scripted backend. Nothing here installs a TIP or touches
// the installed Host.

#include "tsf_edit_fixture.hpp"

#include <windows.h>

#include <cstdio>
#include <memory>
#include <string>

namespace fusion::test {
namespace {

int failures = 0;

#define CHECK(cond)                                                                                \
  do {                                                                                             \
    if (!(cond)) {                                                                                 \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
      ++failures;                                                                                  \
    }                                                                                              \
  } while (0)

RECT window_rect(HWND hwnd) {
  RECT rect{};
  if (hwnd != nullptr)
    GetWindowRect(hwnd, &rect);
  return rect;
}

HWND make_owner_window() {
  static const bool registered = [] {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"FusionCandidateRefreshOwner";
    return RegisterClassExW(&wc) != 0;
  }();
  if (!registered)
    return nullptr;
  return CreateWindowExW(0, L"FusionCandidateRefreshOwner", L"Fusion refresh owner", WS_POPUP, 10,
                         10, 20, 20, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
}

CandidatePage make_page(int entries) {
  CandidatePage page;
  page.layout = CandidateLayout::Vertical;
  page.cursor_index = 0;
  for (int index = 0; index < entries; ++index) {
    CandidateEntry entry;
    entry.label = std::to_string(index + 1) + ".";
    entry.text = "候选" + std::to_string(index + 1);
    page.entries.push_back(std::move(entry));
  }
  return page;
}

class SnapshotBackend final : public Backend {
public:
  bool bind(Binding) override { return true; }
  bool reset(Binding) override { return true; }
  void unbind(Binding) override {}
  bool healthy() const override { return true; }
  std::uint64_t session_id() const override { return session_; }
  LinkStatus link_status() const override {
    return LinkStatus{LinkState::Established, 0, 0};
  }
  BackendBatch send(const BackendStimulus &stimulus) override {
    last = stimulus;
    ++sends;
    BackendBatch batch;
    batch.backend_session_id = session_;
    batch.binding = stimulus.binding;
    batch.stimulus_id = stimulus.stimulus_id;
    batch.disposition = BackendBatch::Disposition::Consumed;
    BackendOperation snapshot;
    snapshot.type = BackendOperation::Type::CandidateSnapshot;
    snapshot.page = page;
    batch.operations.push_back(std::move(snapshot));
    return batch;
  }

  CandidatePage page;
  BackendStimulus last{};
  int sends = 0;

private:
  const std::uint64_t session_ = 7001;
};

KeyAction character_key(char ch) {
  KeyAction action;
  action.type = KeyAction::Type::AppendChar;
  action.ch = ch;
  action.keysym = static_cast<std::uint32_t>(ch);
  action.character = static_cast<unsigned char>(ch);
  return action;
}

void pump_messages() {
  for (int i = 0; i < 1000; ++i) {
    MSG msg{};
    if (!PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
      break;
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
}

struct Fixture {
  std::unique_ptr<SnapshotBackend> backend_storage;
  SnapshotBackend *backend;
  EditFixture fixture;

  Fixture() : backend_storage(std::make_unique<SnapshotBackend>()),
              backend(backend_storage.get()), fixture(std::move(backend_storage)) {
    fixture.context.active_view = true;
    fixture.context.allow_read_sessions = true;
    fixture.entry->candidates.reset();
    backend->page = make_page(2);
  }

  void show_page() {
    require(fixture.service.fixture_key(*fixture.entry, character_key('n')),
            "fixture key reaches the scripted backend");
    require(fixture.entry->candidates != nullptr && fixture.entry->candidates->visible(),
            "candidate page shown");
  }
};

void ownership() {
  // Reposition delivery must follow the owner the latest probe resolved.
  {
    Fixture f;
    const HWND owner_a = make_owner_window();
    const HWND owner_b = make_owner_window();
    CHECK(owner_a != nullptr && owner_b != nullptr);
    f.fixture.context.view.window = owner_a;
    f.fixture.context.view.text_ext = RECT{100, 100, 160, 124};
    f.show_page();
    auto &popup = *f.fixture.entry->candidates;
    CHECK(popup.owner() == owner_a);
    CHECK(popup.owner_from_view());
    const RECT old_rect = window_rect(popup.window());

    f.fixture.context.view.window = owner_b;
    f.fixture.context.view.text_ext = RECT{300, 300, 360, 330};
    f.fixture.service.note_layout_change(f.fixture.entry, f.fixture.entry->generation);
    CHECK(f.fixture.context.grant_one());
    CHECK(f.fixture.entry->candidate_owner == owner_b);
    CHECK(popup.owner() == owner_a); // still the queued request, not delivered yet
    pump_messages();

    CHECK(popup.visible());
    CHECK(popup.owner() == owner_b);
    CHECK(GetWindow(popup.window(), GW_OWNER) == owner_b);
    CHECK((GetWindowLongPtrW(popup.window(), GWL_EXSTYLE) & WS_EX_TOPMOST) != 0);
    CHECK((GetWindowLongPtrW(popup.window(), GWL_EXSTYLE) & WS_EX_NOACTIVATE) != 0);
    CHECK(SendMessageW(popup.window(), WM_MOUSEACTIVATE, 0, 0) == MA_NOACTIVATE);
    const RECT placed = window_rect(popup.window());
    CHECK(placed.left == 360 && placed.top > 330);
    CHECK(placed.left != old_rect.left || placed.top != old_rect.top);
    CHECK(GetForegroundWindow() != popup.window());

    // The old owner's destruction must not take a popup now owned by B with it.
    const HWND current = popup.window();
    DestroyWindow(owner_a);
    CHECK(IsWindow(current));
    CHECK(popup.visible());
    CHECK(GetWindow(current, GW_OWNER) == owner_b);
    DestroyWindow(owner_b);
    CHECK(popup.window() == nullptr);
  }

  // A deliberate hide before delivery wins even though the probe changed owner.
  {
    Fixture f;
    const HWND owner_a = make_owner_window();
    const HWND owner_b = make_owner_window();
    CHECK(owner_a != nullptr && owner_b != nullptr);
    f.fixture.context.view.window = owner_a;
    f.fixture.context.view.text_ext = RECT{100, 100, 160, 124};
    f.show_page();
    auto &popup = *f.fixture.entry->candidates;
    CHECK(popup.owner() == owner_a);

    f.fixture.context.view.window = owner_b;
    f.fixture.context.view.text_ext = RECT{300, 300, 360, 330};
    f.fixture.service.note_layout_change(f.fixture.entry, f.fixture.entry->generation);
    CHECK(f.fixture.context.grant_one());
    CHECK(f.fixture.entry->candidate_owner == owner_b);
    f.fixture.service.OnSetFocus(FALSE);
    CHECK(!popup.visible());
    CHECK(!f.fixture.entry->candidate_page_deferred);
    pump_messages();
    CHECK(!popup.visible());
    CHECK(popup.owner() == owner_a);
    if (popup.window() != nullptr)
      CHECK(popup.tip_window() == nullptr || !IsWindowVisible(popup.tip_window()));
    DestroyWindow(owner_a);
    DestroyWindow(owner_b);
  }

  // Deferred first placement: the hidden window was created under A, the probe resolves B,
  // and delivery shows the deferred page under B at the resolved anchor.
  {
    Fixture f;
    const HWND owner_a = make_owner_window();
    const HWND owner_b = make_owner_window();
    CHECK(owner_a != nullptr && owner_b != nullptr);
    f.fixture.context.view.window = owner_a;
    f.fixture.context.view.text_ext_ok = false;
    f.fixture.service.fixture_key(*f.fixture.entry, character_key('n'));
    auto &popup = *f.fixture.entry->candidates;
    CHECK(!popup.visible());
    CHECK(f.fixture.entry->candidate_page_deferred);
    CHECK(popup.owner() == owner_a);

    f.fixture.context.view.window = owner_b;
    f.fixture.context.view.text_ext = RECT{300, 300, 360, 330};
    f.fixture.context.view.text_ext_ok = true;
    f.fixture.service.note_layout_change(f.fixture.entry, f.fixture.entry->generation);
    CHECK(f.fixture.context.grant_one());
    CHECK(f.fixture.entry->candidate_owner == owner_b);
    pump_messages();
    CHECK(popup.visible());
    CHECK(!f.fixture.entry->candidate_page_deferred);
    CHECK(popup.owner() == owner_b);
    CHECK(GetWindow(popup.window(), GW_OWNER) == owner_b);
    const RECT placed = window_rect(popup.window());
    CHECK(placed.left == 360 && placed.top > 330);
    const HWND current = popup.window();
    DestroyWindow(owner_a);
    CHECK(IsWindow(current) && popup.visible());
    DestroyWindow(owner_b);
    CHECK(popup.window() == nullptr);
  }

  // No-owner fallback: a latest probe that resolves no application window recreates the
  // popup unowned and still topmost and visible.
  {
    Fixture f;
    const HWND owner_a = make_owner_window();
    CHECK(owner_a != nullptr);
    f.fixture.context.view.window = owner_a;
    f.fixture.context.view.text_ext = RECT{100, 100, 160, 124};
    f.show_page();
    auto &popup = *f.fixture.entry->candidates;
    CHECK(popup.owner() == owner_a);

    f.fixture.context.view.window = nullptr;
    f.fixture.context.view.text_ext = RECT{300, 300, 360, 330};
    f.fixture.service.note_layout_change(f.fixture.entry, f.fixture.entry->generation);
    CHECK(f.fixture.context.grant_one());
    CHECK(f.fixture.entry->candidate_owner == nullptr);
    pump_messages();
    CHECK(popup.visible());
    CHECK(popup.owner() == nullptr);
    CHECK(GetWindow(popup.window(), GW_OWNER) == nullptr);
    CHECK((GetWindowLongPtrW(popup.window(), GWL_EXSTYLE) & WS_EX_TOPMOST) != 0);
    const RECT placed = window_rect(popup.window());
    CHECK(placed.left == 360 && placed.top > 330);
    const HWND current = popup.window();
    DestroyWindow(owner_a);
    CHECK(IsWindow(current) && popup.visible());
    popup.destroy();
  }
}

} // namespace
} // namespace fusion::test

int main(int argc, char **argv) {
  if (argc != 2)
    return 2;
  try {
    const std::string mode = argv[1];
    if (mode == "ownership")
      fusion::test::ownership();
    else
      return 2;
    if (fusion::test::failures != 0) {
      std::fprintf(stderr, "candidate_refresh: %d check(s) failed\n", fusion::test::failures);
      return 1;
    }
    std::printf("PASS candidate_refresh %s\n", mode.c_str());
    return 0;
  } catch (const std::exception &error) {
    std::fprintf(stderr, "candidate_refresh: %s\n", error.what());
    return 1;
  }
}
