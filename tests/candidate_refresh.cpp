// R75: candidate presentation transitions through the real TSF service.
//
// These cases drive the production TextService, CandidateView and SemanticController against
// test-owned windows and a recording/scripted backend. Nothing here installs a TIP or touches
// the installed Host.

#include "tsf_edit_fixture.hpp"
#include "tsf/candidate_view.hpp"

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
    entry.label = std::to_string(index + 1) + ". ";
    entry.text = "候选" + std::to_string(index + 1);
    page.entries.push_back(std::move(entry));
  }
  return page;
}

class SnapshotBackend final : public Backend {
public:
  bool bind(Binding) override { return true; }
  std::optional<EntryState> enter(Binding, EntryFacts) override {
    if (!scripted)
      return std::nullopt;
    EntryState result{};
    result.active = true;
    result.pair_focus_class.emplace();
    return result;
  }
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
    if (scripted) {
      batch.context_was_active = true;
      batch.admission = active;
      batch.disposition =
          forward ? BackendBatch::Disposition::Forward : BackendBatch::Disposition::Consumed;
      batch.operations = operations;
      return batch;
    }
    BackendOperation snapshot;
    snapshot.type = BackendOperation::Type::CandidateSnapshot;
    snapshot.page = page;
    batch.operations.push_back(std::move(snapshot));
    return batch;
  }

  bool scripted = false;
  bool active = true;
  bool forward = false;
  std::vector<BackendOperation> operations;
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

RECT test_work_area{0, 0, 2000, 600};
int test_display_dpi = 96;
bool read_test_display(POINT, HWND, RECT &work_area, int &dpi) {
  work_area = test_work_area;
  dpi = test_display_dpi;
  return true;
}

class RecordingBackend final : public Backend {
public:
  explicit RecordingBackend(std::unique_ptr<Backend> inner) : inner_(std::move(inner)) {}
  bool bind(Binding binding) override { return inner_->bind(binding); }
  bool reset(Binding binding) override { return inner_->reset(binding); }
  void unbind(Binding binding) override { inner_->unbind(binding); }
  bool healthy() const override { return inner_->healthy(); }
  std::uint64_t session_id() const override { return inner_->session_id(); }
  LinkStatus link_status() const override { return inner_->link_status(); }
  BackendBatch send(const BackendStimulus &stimulus) override {
    last = stimulus;
    ++sends;
    return inner_->send(stimulus);
  }

  BackendStimulus last{};
  int sends = 0;

private:
  std::unique_ptr<Backend> inner_;
};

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

// Drive actual T/K callbacks with scripted engine results. No system input.
void pair_typing() {
  using Type = BackendOperation::Type;
  static unsigned left, right;
  auto run = [](WPARAM key, bool composing, const char *inside, bool erase,
                const char *pair = "（）", const char *close = "）", bool report_end = false) {
    Fixture owner;
    auto &f = owner.fixture;
    auto &backend = *owner.backend;
    auto &store = f.context.store;
    backend.scripted = true;
    f.service.fixture_conditions = {
        true, true, true, true, false, reinterpret_cast<HWND>(f.entry), reinterpret_cast<HWND>(&f)};
    left = right = 0;
    f.service.fixture_send = [](INPUT *events, UINT count) {
      require(count == 2, "one complete arrow");
      if (events->ki.wVk == VK_LEFT)
        ++left;
      else if (events->ki.wVk == VK_RIGHT)
        ++right;
      return count;
    };
    backend.operations = {{Type::CommitText, pair}};
    backend.operations.front().pair_left = true;
    require(f.claim('A') && f.press('A'), "admitted opening");
    f.service.fixture_pump();
    require(left == 1 && f.service.fixture_open().active(), "open before typing");
    if (report_end) {
      f.echo_arrow(VK_LEFT, EditFixture::Callbacks::Test);
      require(f.service.fixture_open().active(), "unmarked Left keeps pair before typing");
    }
    const wchar_t closing = std::string_view(close) == "）"  ? L'）'
                            : std::string_view(close) == "”" ? L'”'
                                                             : L'’';
    store.selection_start = --store.caret;
    if (composing) {
      backend.operations = {{Type::SetPreedit, "old"}};
      require(f.claim('B') && f.press('B') && f.entry->composition, "start composing");
    }
    if (key == VK_SHIFT) {
      for (int i = 0; i < 2; ++i) {
        backend.operations.clear();
        backend.forward = true;
        require(f.claim(key), "route modifier press");
        f.press(key);
        if (!i && composing)
          backend.operations = {{Type::CommitText, "word"}, {Type::SetPreedit, ""}};
        backend.forward = !composing;
        if (erase && composing)
          store.refuse_all_writes = true;
        BOOL eaten = FALSE;
        NeutralKeyboard keyboard;
        require(f.service.OnTestKeyUp(&f.context, key, 0, &eaten) == S_OK && eaten &&
                    f.service.OnKeyUp(&f.context, key, 0, &eaten) == S_OK &&
                    backend.last.type == BackendStimulus::Type::KeyRelease,
                "routed lone Shift");
        backend.forward = false;
        if (erase && composing) {
          require(!f.service.fixture_open().active(), "refused toggle commit ends placement");
          return;
        }
        require(f.service.fixture_open().active(), "lone Shift preserves placement");
        if (i == 0) {
          backend.operations = {{Type::CommitText, "W"}};
          backend.active = false;
          require(f.claim('W') && f.press('W'), "first letter between toggles");
          for (auto native : {'O', 'R', 'D'}) {
            require(!f.claim(native), "application owns following letters");
            store.text.insert(store.caret, 1, static_cast<wchar_t>(native));
            store.selection_start = ++store.caret;
          }
          backend.active = true;
        }
      }
      require(store.caret == (composing ? 15u : 11u), "toggle commits and native letters once");
    } else if (inside) {
      backend.operations = {{Type::CommitText, inside}};
      require(f.claim('B') && f.press('B'), "interior commit");
      if (erase) {
        require(!f.claim(VK_BACK), "application owns deletion");
        store.text.erase(--store.caret, 1);
        store.selection_start = store.caret;
      }
    } else if (composing) {
      backend.operations = {{Type::CommitText, report_end ? "nihao" : "word"},
                            {Type::SetPreedit, ""}};
      require(f.claim(key) && f.press(key) && !f.entry->composition, "engine uses editing key");
    } else {
      require(!f.claim(key) && !f.service.fixture_open().active(), "native key ends placement");
      return;
    }
    const auto writes = store.writes;
    if (report_end)
      require(store.text.substr(7, store.caret - 7) == (key == VK_RETURN ? L"nihao" : L"WORD"),
              "letters inside before the closing key");
    store.report_end = report_end;
    const bool quote = std::string_view(close) != "）";
    backend.operations = {{Type::CommitText, quote ? pair : close}};
    backend.operations.front().pair_left = quote;
    backend.operations.front().pass_over = close;
    require(f.claim('C') && f.press('C'), "admitted closing");
    f.service.fixture_pump();
    require(left == 1 && right == 1 && store.writes == writes && store.text.back() == closing &&
                !f.service.fixture_open().active(),
            "one Right and no duplicate after typing");
    if (report_end)
      f.echo_arrow(VK_RIGHT, EditFixture::Callbacks::Test);
  };
  for (auto key : {VK_RETURN, VK_TAB, VK_ESCAPE, VK_DELETE, VK_LEFT, VK_RIGHT, VK_UP, VK_DOWN,
                   VK_PRIOR, VK_NEXT, VK_HOME, VK_END}) {
    run(key, true, nullptr, false);
    run(key, false, nullptr, false);
  }
  for (auto key : {VK_CONTROL, VK_MENU})
    run(key, false, nullptr, false);
  for (auto text : {"——", "……", "·", "￥", "“”", "‘’", "‐‧￠￦"})
    for (bool erase : {false, true})
      run(0, false, text, erase);
  for (bool composing : {false, true})
    run(VK_SHIFT, composing, nullptr, false);
  run(VK_SHIFT, true, nullptr, true);
  for (auto key : {VK_SHIFT, VK_RETURN}) {
    run(key, key == VK_RETURN, nullptr, false, "（）", "）", true);
    run(key, key == VK_RETURN, nullptr, false, "“”", "”", true);
    run(key, key == VK_RETURN, nullptr, false, "‘’", "’", true);
  }
}

CandidatePage make_scroll_page() {
  CandidatePage page;
  page.arrangement = CandidateArrangement::Scroll;
  page.layout = CandidateLayout::Horizontal;
  page.font.family = "Microsoft YaHei UI";
  page.font.size_pt = 48;
  page.page_size = 5;
  page.current_page = 0;
  page.window_first_page = 0;
  page.total_pages = 12;
  page.has_prev = true;
  page.has_next = true;
  page.cursor_index = 0;
  for (int index = 0; index < 5; ++index) {
    CandidateEntry entry;
    entry.label = std::to_string(index + 1) + ". ";
    entry.text = "候选" + std::to_string(index + 1);
    page.entries.push_back(std::move(entry));
  }
  return page;
}

void prepare_scroll(Fixture &f, int dpi, int work_height, int work_width = 2000) {
  test_work_area = RECT{0, 0, work_width, work_height};
  test_display_dpi = dpi;
  f.backend->page = make_scroll_page();
  f.fixture.context.view.window = nullptr;
  f.fixture.context.view.text_ext = RECT{100, 100, 160, 124};
  f.fixture.context.view.text_ext_ok = true;
  f.fixture.entry->candidates = std::make_unique<CandidateView>();
  f.fixture.entry->candidates->set_display_reader(&read_test_display);
}

void send_dpi_changed(CandidateView &popup, int dpi) {
  RECT suggested{0, 0, 800, 500};
  SendMessageW(popup.window(), WM_DPICHANGED, MAKEWPARAM(dpi, dpi),
               reinterpret_cast<LPARAM>(&suggested));
}

void send_key(Fixture &f, char ch) {
  require(f.fixture.service.fixture_key(*f.fixture.entry, character_key(ch)),
          "fixture key reaches the scripted backend");
}

void send_candidate_action(Fixture &f, CandidateAction action) {
  f.fixture.service.on_candidate_hit(f.fixture.entry, f.fixture.entry->generation, action, -1);
}

void send_candidate_action(EditFixture &f, CandidateAction action) {
  f.service.on_candidate_hit(f.entry, f.entry->generation, action, -1);
}

EditingContext *moving_store = nullptr;
WNDPROC previous_proc = nullptr;
LRESULT CALLBACK track_move(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_WINDOWPOSCHANGING && !(reinterpret_cast<WINDOWPOS *>(lp)->flags & SWP_NOMOVE))
    moving_store->layout();
  return CallWindowProcW(previous_proc, hwnd, msg, wp, lp);
}

void latency() {
  Fixture f;
  f.show_page();
  LARGE_INTEGER freq{}, start{}, end{};
  QueryPerformanceFrequency(&freq);
  std::vector<double> samples;
  for (int i = 0; i < 550; ++i) {
    QueryPerformanceCounter(&start);
    send_key(f, 'n');
    QueryPerformanceCounter(&end);
    if (i >= 50)
      samples.push_back(1e6 * static_cast<double>(end.QuadPart - start.QuadPart) /
                        static_cast<double>(freq.QuadPart));
    pump_messages();
  }
  std::sort(samples.begin(), samples.end());
  std::printf("500 page keys us median=%.2f p95=%.2f\n", samples[250], samples[474]);
}

void layout_burst() {
  for (int stop = 0; stop < 5; ++stop) {
    Fixture f;
    auto &store = f.fixture.context;
    store.view.text_ext = RECT{100, 100, 160, 124};
    f.show_page();
    auto &popup = *f.fixture.entry->candidates;
    const HWND new_owner = stop == 4 ? make_owner_window() : nullptr;
    if (stop == 4) {
      require(new_owner != nullptr, "second view owner");
      store.view.window = new_owner;
    }
    store.layout();
    CHECK(store.grant_one());
    MSG msg{};
    CHECK((stop == 4) == !!PeekMessageW(&msg, popup.window(), CandidateView::reposition_message,
                        CandidateView::reposition_message, PM_NOREMOVE));
    for (int i = 0; i < 100; ++i) {
      store.view.text_ext = RECT{100, 100 + i, 160 + i, 124 + i};
      store.layout();
    }
    if (stop == 1)
      f.fixture.service.OnSetFocus(FALSE);
    if (stop == 2)
      f.fixture.service.OnPopContext(&store);
    if (stop == 3)
      popup.destroy();
    const auto until = GetTickCount64() + 100;
    while (GetTickCount64() < until) {
      pump_messages();
      store.grant_one();
      Sleep(1);
    }
    if (stop == 0 || stop == 4) {
      CHECK(store.read_async_requests == 2);
      CHECK(popup.visible());
      CHECK(f.fixture.entry->candidate_anchor.x == 259);
      CHECK(f.fixture.entry->candidate_anchor.y == 223);
      if (new_owner) {
        CHECK(popup.owner() == new_owner);
        DestroyWindow(new_owner);
      }
    } else {
      CHECK(store.read_async_requests == 1);
      if (stop == 2)
        CHECK(store.layout_sink == nullptr);
      else
        CHECK(!popup.visible());
    }
  }
}

void feedback() {
  for (int cause = 0; cause < 4; ++cause) {
    Fixture f;
    auto &store = f.fixture.context;
    store.view.text_ext = RECT{100, 100, 160, 124};
    f.show_page();
    pump_messages();
    auto &page = *f.fixture.entry->candidates;
    HWND hwnd = page.window();
    require(store.layout_sink != nullptr, "layout sink advised");
    moving_store = &store;
    if (cause == 2)
      previous_proc = reinterpret_cast<WNDPROC>(
          SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(track_move)));
    if (cause == 0 || cause == 3)
      store.view.feedback = [&] {
        if (cause == 3)
          OffsetRect(&store.view.text_ext, store.view.text_ext.left == 110 ? 1 : -1, 0);
        store.layout();
      };
    OffsetRect(&store.view.text_ext, 10, 5);
    store.layout();
    InvalidateRect(hwnd, nullptr, FALSE);
    PostMessageW(hwnd, WM_KEYDOWN, VK_F24, 0);
    bool paint = false, key = false;
    unsigned grants = 0;
    const auto until = GetTickCount64() + 300;
    while (GetTickCount64() < until) {
      if (store.grant_one()) {
        ++grants;
        if (cause == 1)
          store.layout();
      }
      MSG message{};
      if (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        if (message.hwnd == hwnd) {
          paint |= message.message == WM_PAINT;
          key |= message.message == WM_KEYDOWN;
        }
        DispatchMessageW(&message);
      } else {
        Sleep(1);
      }
    }
    if (cause == 2)
      SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(previous_proc));
    moving_store = nullptr;
    std::printf("cause=%d grants=%u paint=%d key=%d visible=%d\n", cause, grants, paint, key,
                page.visible());
    CHECK(grants >= 2 && grants <= 22);
    CHECK(paint && key && page.visible());
  }
}

void run_dpi_key() {
  Fixture f;
  prepare_scroll(f, 96, 600);
  f.show_page();
  auto &popup = *f.fixture.entry->candidates;
  CHECK(popup.row_capacity() == 5);
  const int sends_before = f.backend->sends;
  test_display_dpi = 192;
  send_dpi_changed(popup, 192);
  CHECK(popup.row_capacity() == 2);
  CHECK(f.backend->sends == sends_before);
  send_key(f, 'i');
  CHECK(f.backend->sends == sends_before + 1);
  CHECK(f.backend->last.window_rows == 2);
}

void run_dpi_action() {
  Fixture f;
  prepare_scroll(f, 96, 600);
  f.show_page();
  auto &popup = *f.fixture.entry->candidates;
  CHECK(popup.row_capacity() == 5);
  const int sends_before = f.backend->sends;
  test_display_dpi = 192;
  send_dpi_changed(popup, 192);
  CHECK(popup.row_capacity() == 2);
  CHECK(f.backend->sends == sends_before);
  send_candidate_action(f, CandidateAction::PageNext);
  CHECK(f.backend->sends == sends_before + 1);
  CHECK(f.backend->last.type == BackendStimulus::Type::PageNext);
  CHECK(f.backend->last.window_rows == 2);
}

void run_reverse() {
  Fixture f;
  prepare_scroll(f, 192, 600);
  f.show_page();
  auto &popup = *f.fixture.entry->candidates;
  CHECK(popup.row_capacity() == 2);
  const int sends_before = f.backend->sends;
  test_display_dpi = 96;
  send_dpi_changed(popup, 96);
  CHECK(popup.row_capacity() == 5);
  CHECK(f.backend->sends == sends_before);
  send_key(f, 'i');
  CHECK(f.backend->sends == sends_before + 1);
  CHECK(f.backend->last.window_rows == 5);
}

void run_posted() {
  Fixture f;
  prepare_scroll(f, 96, 600);
  f.show_page();
  auto &popup = *f.fixture.entry->candidates;
  CHECK(popup.row_capacity() == 5);
  const int sends_before = f.backend->sends;
  test_display_dpi = 192;
  popup.request_reposition();
  pump_messages();
  CHECK(popup.visible());
  CHECK(popup.row_capacity() == 2);
  CHECK(f.backend->sends == sends_before);
  send_key(f, 'i');
  CHECK(f.backend->sends == sends_before + 1);
  CHECK(f.backend->last.window_rows == 2);
  send_candidate_action(f, CandidateAction::PageNext);
  CHECK(f.backend->sends == sends_before + 2);
  CHECK(f.backend->last.type == BackendStimulus::Type::PageNext);
  CHECK(f.backend->last.window_rows == 2);
}

void run_two_changes() {
  Fixture f;
  prepare_scroll(f, 96, 600);
  f.show_page();
  auto &popup = *f.fixture.entry->candidates;
  CHECK(popup.row_capacity() == 5);
  const int sends_before = f.backend->sends;
  test_display_dpi = 144;
  send_dpi_changed(popup, 144);
  CHECK(popup.row_capacity() > 2 && popup.row_capacity() < 5);
  CHECK(f.backend->sends == sends_before);
  test_display_dpi = 192;
  send_dpi_changed(popup, 192);
  CHECK(popup.row_capacity() == 2);
  CHECK(f.backend->sends == sends_before);
  send_key(f, 'i');
  CHECK(f.backend->sends == sends_before + 1);
  CHECK(f.backend->last.window_rows == 2);
}

#ifndef FUSION_CLIENT_TESTS_ONLY
void engine_pair() {
  static unsigned left, right;
  for (int mode = 0; mode < 3; ++mode) {
    const bool composing = mode == 1;
    FcitxBackendOptions options;
    options.fixture_executable = [](std::uint64_t) { return std::string("code.exe"); };
    EditFixture f(make_fcitx_backend(options));
    auto &store = f.context.store;
    f.service.fixture_conditions = {
        true, true, true, true, false, reinterpret_cast<HWND>(f.entry), reinterpret_cast<HWND>(&f)};
    left = right = 0;
    f.service.fixture_send = [](INPUT *events, UINT count) {
      require(count == 2, "complete marked batch");
      if (events->ki.wVk == VK_LEFT)
        ++left;
      else if (events->ki.wVk == VK_RIGHT)
        ++right;
      return count;
    };
    auto dispatch = [&](int vk, char ch, bool shift) {
      require(f.service.fixture_key(*f.entry, translate_key(vk, false, false, false, ch, shift)),
              "real dispatch");
    };
    auto toggle = [&] {
      NeutralKeyboard keyboard;
      require(f.claim(VK_LSHIFT), "relay Shift");
      f.press(VK_LSHIFT);
      BOOL eaten = FALSE;
      require(f.service.OnTestKeyUp(&f.context, VK_LSHIFT, 0, &eaten) == S_OK && eaten &&
                  f.service.OnKeyUp(&f.context, VK_LSHIFT, 0, &eaten) == S_OK && !eaten,
              "real routed release keeps Forward");
      require(f.service.fixture_open().active(), "real toggle keeps placement");
    };
    dispatch('9', '(', true);
    f.service.fixture_pump();
    require(left == 1 && f.service.fixture_open().active(), "real engine opening");
    store.selection_start = --store.caret;
    if (composing) {
      dispatch('N', 'n', false);
      dispatch('I', 'i', false);
      require(f.entry->composition, "compose before switching");
    }
    toggle();
    require(!f.entry->composition && store.caret > (composing ? 7u : 6u), "switch settles text");
    const auto prior = store.caret;
    dispatch('W', 'W', true);
    auto native = [&](int vk, wchar_t value) {
      require(!f.claim(vk), "native English typing");
      store.text.insert(store.caret, 1, value);
      store.selection_start = ++store.caret;
    };
    native('O', L'o');
    native('R', L'r');
    native('D', L'd');
    require(store.text.substr(prior, 4) == L"Word", "exactly one English word");
    if (mode == 2) {
      NeutralKeyboard keyboard;
      BYTE keys[256]{};
      keys[VK_SHIFT] = 0x80;
      BOOL eaten = TRUE;
      require(SetKeyboardState(keys) &&
                  f.service.OnTestKeyDown(&f.context, '0', 0, &eaten) == S_OK && !eaten && !right,
              "English half-width close stays native");
      store.text.insert(store.caret, 1, L')');
      store.selection_start = ++store.caret;
    }
    toggle();
    const auto writes = store.writes;
    dispatch('0', ')', true);
    f.service.fixture_pump();
    require(left == 1 && right == 1 && store.writes == writes &&
                store.caret + 1 == store.text.size() && store.text.back() == L'）' &&
                !f.service.fixture_open().active(),
            "one Right and no second mark after real toggles");
  }
}

void run_grouping() {
  FcitxBackendOptions options;
  options.fixture_candidate_layout = "AutoScroll";
  auto recording = std::make_unique<RecordingBackend>(make_fcitx_backend(options));
  RecordingBackend *backend = recording.get();
  EditFixture fixture(std::move(recording));
  fixture.context.active_view = true;
  fixture.context.view.window = nullptr;
  fixture.context.view.text_ext = RECT{100, 100, 160, 124};
  fixture.entry->candidates = std::make_unique<CandidateView>();
  test_work_area = RECT{0, 0, 2000, 190};
  test_display_dpi = 96;
  fixture.entry->candidates->set_display_reader(&read_test_display);

  for (const char ch : std::string("nihao"))
    require(fixture.service.fixture_key(*fixture.entry, character_key(ch)),
            "real backend key dispatch");
  auto &popup = *fixture.entry->candidates;
  CHECK(popup.visible());
  CHECK(popup.row_capacity() == 5);
  const auto &before = fixture.entry->semantic.displayed_page();
  CHECK(before && before->page_size > 0);
  const int page_size = before ? before->page_size : 0;
  const int sends_before = backend->sends;

  test_display_dpi = 192;
  send_dpi_changed(popup, 192);
  CHECK(popup.row_capacity() == 2);
  CHECK(backend->sends == sends_before);

  send_candidate_action(fixture, CandidateAction::PageNext);
  CHECK(backend->sends == sends_before + 1);
  CHECK(backend->last.type == BackendStimulus::Type::PageNext);
  CHECK(backend->last.window_rows == 2);
  const auto &after = fixture.entry->semantic.displayed_page();
  CHECK(after && page_size > 0);
  CHECK(after && after->entries.size() == static_cast<std::size_t>(page_size) * 2);
}
#endif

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
  // D1: tests never query the installed tray; the product default stays the real check.
  fusion::tsf::CandidateView::set_default_tray_bridge(fusion::tsf::CandidateView::no_tray_bridge());
  try {
    const std::string mode = argv[1];
    if (mode == "pair_typing")
      fusion::test::pair_typing();
    else if (mode == "latency")
      fusion::test::latency();
    else if (mode == "burst")
      fusion::test::layout_burst();
    else if (mode == "feedback")
      fusion::test::feedback();
    else if (mode == "ownership")
      fusion::test::ownership();
    else if (mode == "dpi_key")
      fusion::test::run_dpi_key();
    else if (mode == "dpi_action")
      fusion::test::run_dpi_action();
    else if (mode == "reverse")
      fusion::test::run_reverse();
    else if (mode == "posted")
      fusion::test::run_posted();
    else if (mode == "two_changes")
      fusion::test::run_two_changes();
#ifndef FUSION_CLIENT_TESTS_ONLY
    else if (mode == "engine_pair")
      fusion::test::engine_pair();
    else if (mode == "grouping")
      fusion::test::run_grouping();
#endif
    else
      return 2;
    if (fusion::tsf::CandidateView::production_tray_lookup_count() != 0) {
      std::fprintf(stderr, "candidate_refresh: test reached the production tray lookup\n");
      return 1;
    }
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
