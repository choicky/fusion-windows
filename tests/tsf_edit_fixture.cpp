#include "tsf_edit_fixture.hpp"
#include <iostream>
#include <vector>

namespace fusion::test {
namespace {
void pair_motion() {
  using Motion = tsf::PairMotion;
  using R = Motion::Result;
  static std::vector<R> reports;
  reports.clear();
  Motion motion([](R result) { reports.push_back(result); });
  auto reported = [](R expected) {
    require(reports.size() == 1 && reports.front() == expected, "one terminal pair reason");
    reports.clear();
  };
  for (int key : {VK_SHIFT, VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN})
    require(Motion::modifiers_held([key](int vk) { return vk == key; }),
            "each modifier independently prevents sending");
  const Key effect{{7, 1, 1}, 4};
  int entry = 0;
  const auto window = reinterpret_cast<HWND>(&entry);
  const auto root = reinterpret_cast<HWND>(&motion);
  bool direction = false;
  auto watch = [&] {
    auto origin = motion.begin();
    origin.focus = window;
    origin.foreground = root;
    motion.watch({origin, &entry, 1, effect, 0, direction});
  };
  ULONGLONG now = 0;
  unsigned calls = 0;
  UINT sent = 2;
  bool release_ok = true;
  bool waiting = false;
  unsigned releases = 0;
  Motion::Conditions good{true, true, true, true, false, window, root};
  auto facts = good;
  auto pump = [&] {
    return motion.pump([&] { return now; }, [&](const auto &) { return facts; },
                       [&](INPUT *events, UINT count) -> UINT {
                         if (count == 1) {
                           require(events->ki.wVk == (direction ? VK_RIGHT : VK_LEFT) &&
                                       events->ki.dwExtraInfo == Motion::marker &&
                                       events->ki.dwFlags ==
                                           (KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP),
                                   "partial delivery retries only the marked release");
                           ++releases;
                           return release_ok;
                         }
                         require(count == 2, "one down/up batch");
                         for (int i = 0; i < 2; ++i)
                           require(events[i].type == INPUT_KEYBOARD &&
                                       events[i].ki.wVk == (direction ? VK_RIGHT : VK_LEFT) &&
                                       events[i].ki.dwExtraInfo == Motion::marker &&
                                       events[i].ki.dwFlags ==
                                           DWORD(KEYEVENTF_EXTENDEDKEY | (i ? KEYEVENTF_KEYUP : 0)),
                                   "one marked extended arrow down/up");
                         ++calls;
                         return sent;
                       },
                       [&] { return waiting; });
  };
  auto applied = [&] {
    require(motion.settle(&entry, 1, effect, true, now), "matching pair settled");
  };
  watch();
  require(!motion.settle(&entry, 1, {effect.binding, 3}, true, now) &&
              !motion.settle(&entry, 1, {{7, 1, 2}, 4}, true, now) &&
              !motion.settle(&entry, 2, effect, true, now),
          "neither an earlier word nor a stale generation arms a motion");
  pump();
  require(!calls, "no motion before delayed write");
  applied();
  pump();
  pump();
  require(calls == 1, "exactly once after actual write");
  reported(R::Sent);
  watch();
  motion.settle(&entry, 1, effect, false, now);
  pump();
  require(calls == 1, "refused write");
  reported(R::Write);
  constexpr R reasons[] = {R::Context, R::Queue,      R::Composition, R::Class,
                           R::Focus,   R::Foreground, R::Cancelled,   R::Timeout};
  for (int condition = 0; condition < 16; ++condition) {
    direction = condition >= 8;
    watch();
    applied();
    facts.modifiers = true;
    require(pump() == Motion::Result::Wait, "modifier defers without blocking");
    facts = good;
    switch (condition % 8) {
    case 0:
      facts.same_context = false;
      break;
    case 1:
      facts.queue_empty = false;
      break;
    case 2:
      facts.idle = false;
      break;
    case 3:
      facts.class_matches = false;
      break;
    case 4:
      facts.focus = root;
      break;
    case 5:
      facts.foreground = window;
      break;
    case 6:
      motion.cancel();
      break;
    case 7:
      facts.modifiers = true;
      now += Motion::limit_ms;
      break;
    }
    require(pump() == (condition % 8 == 6 ? R::None : reasons[condition % 8]), "pump reason");
    facts = good;
    require(pump() == R::None, "terminal outcome is consumed");
    reported(reasons[condition % 8]);
    require(calls == 1, "recheck every condition after wait, never retry a cancellation");
  }
  for (bool forward : {false, true}) {
    direction = forward;
    const auto before = calls;
    watch();
    applied();
    facts.modifiers = true;
    pump();
    now += Motion::limit_ms - 1;
    facts = good;
    pump();
    require(calls == before + 1, "modifier release in time");
    reported(R::Sent);
    watch();
    applied();
    facts.modifiers = true;
    require(pump() == R::Wait, "wait before late release");
    now += Motion::limit_ms + 1;
    facts = good;
    require(pump() == R::Timeout && calls == before + 1, "release just after deadline");
    reported(R::Timeout);
    watch();
    applied();
    const auto reentered = motion.pump([&] { return now; },
                                       [&](const auto &) {
                                         motion.cancel();
                                         return good;
                                       },
                                       [&](auto *, UINT) {
                                         ++calls;
                                         return 2u;
                                       },
                                       [] { return false; });
    require(reentered == R::Cancelled && calls == before + 1,
            "reentrant cancellation during checks");
    reported(R::Cancelled);
    watch();
    applied();
    watch();
    reported(R::Cancelled);
    applied();
    pump();
    require(calls == before + 2, "second pair cancels first pending motion");
    reported(R::Sent);
  }
  for (bool forward : {false, true}) {
    direction = forward;
    for (const auto outcome : {R::Failed, R::Released, R::ReleaseFailed, R::Sent, R::Input}) {
      const auto before = calls;
      const auto ups = releases;
      waiting = outcome == R::Input;
      release_ok = outcome == R::Released;
      sent = outcome == R::Failed ? 0 : outcome == R::Sent ? 2 : 1;
      watch();
      applied();
      require(pump() == outcome && pump() == R::None, "one outcome per motion");
      reported(outcome);
      require(calls == before + unsigned(!waiting) &&
                  releases == ups + unsigned(!waiting && sent == 1),
              "one press at most, one release repair only on partial delivery");
    }
  }

  // The application ends composition before the asynchronous grant arrives.
  {
    EditFixture f;
    f.start_old_preedit();
    auto &pending = f.service.fixture_pair_motion();
    pending = Motion([](R result) { reports.push_back(result); });
    const auto pair = f.queue(Kind::Effect, "（）");
    auto origin = pending.begin();
    origin.focus = window;
    origin.foreground = root;
    pending.watch({origin, f.entry, f.entry->generation, pair});
    f.service.schedule_async_pump(*f.entry);
    require(SUCCEEDED(f.service.OnCompositionTerminated(1, &f.context.composition)) &&
                f.entry->semantic.pending().empty(),
            "external termination removes the waiting effect");
    reported(R::Cancelled);
    require(f.context.grant_one() && !f.context.insertions, "late grant cannot insert");
    pending.cancel();
    require(reports.empty(), "no second report after cancellation");
  }

  // Use actual edit grants and readback, but pump only into a local sender.
  for (int outcome = 0; outcome < 6; ++outcome) {
    EditFixture f;
    auto &pending = f.service.fixture_pair_motion();
    auto origin = pending.begin();
    origin.focus = window;
    origin.foreground = root;
    if (outcome == 0)
      f.queue(Kind::Effect, "word");
    const auto pair = f.queue(Kind::Effect, "（）");
    f.queue(Kind::State, "");
    pending.watch({origin, f.entry, f.entry->generation, pair});
    f.context.store.refuse_all_writes = outcome == 1;
    f.context.store.mismatch = outcome == 2;
    f.context.store.refuse_selection = outcome == 3;
    f.service.schedule_async_pump(*f.entry);
    if (outcome == 4)
      f.claim('A');
    if (outcome == 5)
      f.service.OnSetFocus(FALSE);
    require(f.context.grant_one(), "delayed edit grant");
    unsigned attempts = 0;
    pending.pump(
        GetTickCount64,
        [&](const auto &) {
          auto current = good;
          current.queue_empty = f.entry->semantic.pending().empty();
          return current;
        },
        [&](auto *, UINT) {
          ++attempts;
          return 2u;
        },
        [] { return false; });
    require(attempts == unsigned(outcome == 0 || outcome == 2 || outcome == 3),
            "accepted write suffices despite readback or caret refusal, unless cancelled");
  }

  // A real effect barrier would claim an ordinary arrow. The marked one must
  // leave it, including its pending write, alone in both callback shapes.
  for (const auto arrow : {VK_LEFT, VK_RIGHT})
    for (bool composing : {false, true})
      for (bool test_first : {false, true}) {
        EditFixture f;
        if (composing)
          f.start_old_preedit();
        const auto writes = f.context.store.writes;
        f.queue(Kind::Effect, "earlier");
        const auto previous = SetMessageExtraInfo(Motion::marker);
        BOOL eaten = TRUE;
        constexpr LPARAM extended = 1L << 24;
        if (test_first)
          require(f.service.OnTestKeyDown(&f.context, arrow, extended, &eaten) == S_OK && !eaten,
                  "own T passes");
        require(f.service.OnKeyDown(&f.context, arrow, extended, &eaten) == S_OK && !eaten &&
                    f.service.OnTestKeyUp(&f.context, arrow, extended, &eaten) == S_OK && !eaten &&
                    f.service.OnKeyUp(&f.context, arrow, extended, &eaten) == S_OK && !eaten,
                "own K and releases pass");
        SetMessageExtraInfo(previous);
        require(f.context.store.writes == writes && f.entry->semantic.pending().size() == 1 &&
                    f.claim(arrow),
                "real arrow still sees barrier");
      }
}

#ifdef FUSION_PAIR_TABLE_TEST
void motion_sequence(const std::string &pair, const std::string &close, bool same_key) {
  EditFixture f;
  f.entry->semantic.fixture_motion_client();
  auto &s = f.context.store;
  auto &facts = f.service.fixture_conditions;
  facts = {
      true, true, true, true, false, reinterpret_cast<HWND>(f.entry), reinterpret_cast<HWND>(&f)};
  static unsigned left, right;
  left = right = 0;
  f.service.fixture_send = [](INPUT *events, UINT count) {
    require(count == 2, "whole marked batch");
    if (events->ki.wVk == VK_LEFT)
      ++left;
    else if (events->ki.wVk == VK_RIGHT)
      ++right;
    return count;
  };
  SemanticDecision decision;
  auto append = [&](const std::string &text, bool opening, bool marked) {
    auto &core = f.entry->semantic.core();
    const auto key = core.own(Kind::Effect, true);
    require(key && core.propose_effect(*key, 0) == Result::Accepted, "motion commit admitted");
    BackendOperation op{BackendOperation::Type::CommitText, text};
    op.pair_left = opening;
    if (marked)
      op.pass_over = close;
    decision.frontend.push_back({op, *key});
  };
  append(pair, true, same_key);
  f.service.fixture_enqueue(*f.entry, decision);
  f.service.apply_frontend(*f.entry, 1);
  require(!f.service.fixture_open().active() && s.writes == 1, "no tracking before Left");
  f.service.fixture_pump();
  require(left == 1 && !right && f.service.fixture_open().active(), "track only after Left");
  s.selection_start = --s.caret; // simulate delivery in this fixture only
  decision.frontend.clear();
  append("word", false, false);
  append(same_key ? pair : close, same_key, true);
  f.service.fixture_enqueue(*f.entry, decision);
  f.service.apply_frontend(*f.entry, 1);
  require(s.writes == 2 && s.caret + 1 == s.text.size() && !right, "word before close");
  f.service.fixture_pump();
  require(left == 1 && right == 1 && s.writes == 2 && !f.service.fixture_open().active() &&
              f.entry->semantic.pending().empty(),
          "one motion each way");
}
#endif

void pair_edits() {
  auto apply = [](EditFixture &f, const std::string &text, std::optional<unsigned> cursor = {},
                  const std::string &mark = {}) {
    auto &core = f.entry->semantic.core();
    const auto key = core.own(Kind::Effect, true);
    require(key && core.propose_effect(*key, 0) == Result::Accepted, "admit commit");
    BackendOperation op{BackendOperation::Type::CommitText, text};
    op.commit_cursor = cursor;
    op.paired_caret = cursor.has_value();
    op.pass_over = mark;
    SemanticDecision decision;
    decision.frontend.push_back({op, *key});
    f.service.fixture_enqueue(*f.entry, decision);
    require(f.service.apply_frontend(*f.entry, 1) == 1, "one settled commit");
    f.context.notify_selection();
  };
#ifdef FUSION_PAIR_TABLE_TEST
  struct MarkPair {
    std::string_view open, close;
    bool sameKey = false;
  };
#include "pair_fixture.inc"
  static_assert(std::size(pairs) == 14);
  for (const auto &item : pairs) {
    EditFixture f;
    const std::string close(item.close);
    const auto text = std::string(item.open) + close;
    motion_sequence(text, close, item.sameKey);
    const auto offset = static_cast<unsigned>(item.open.size());
    apply(f, text, offset, item.sameKey ? close : "");
    auto &store = f.context.store;
    const auto between = store.caret;
    require(between + 1 == store.text.size(), "inside pair");
    apply(f, "word");
    apply(f, item.sameKey ? text : close, item.sameKey ? std::optional(offset) : std::nullopt,
          close);
    require(store.writes == 2 && store.caret == between + 5 && store.caret == store.text.size(),
            "shared module pair: open, type inside, pass");
  }
#endif
  {
    EditFixture f;
    apply(f, "（）", 3);
    apply(f, "“”", 3, "”");
    apply(f, "“”", 3, "”");
    apply(f, "）", {}, "）");
    require(f.context.store.text == L"prefix（“”）" && f.context.store.writes == 2 &&
                f.context.store.caret == 10,
            "nested pairs and same-key quotes");
  }
  for (int mode = 0; mode < 6; ++mode) {
    EditFixture f;
    auto &s = f.context.store;
    apply(f, "（）", 3);
    if (mode == 1)
      s.caret = s.selection_start = s.text.size();
    if (mode == 2)
      s.text.back() = L'x';
    if (mode == 3)
      --s.selection_start;
    s.unreadable = mode == 4;
    s.refuse_selection = mode == 5;
    const auto old = s.text;
    auto expected = old;
    if (mode)
      expected.replace(s.selection_start, s.caret - s.selection_start, L"）");
    apply(f, "）", {}, "）");
    require(s.text == expected && s.writes == 1u + unsigned(mode != 0),
            "pass only with an empty selection, exact read and successful caret");
  }
  for (int mode = 0; mode < 3; ++mode) {
    EditFixture f;
    f.context.refuse_sink = mode == 0;
    apply(f, "（）", 3);
    if (mode == 2)
      require(f.claim(VK_BACK), "claim before intervening selection");
    f.context.notify_selection(); // selection moved away and back
    if (mode == 2) {
      require(f.press(VK_BACK) && f.context.store.text == L"prefix）",
              "selection change after claim uses ordinary deletion");
    } else {
      require(!f.claim(VK_BACK) && !f.entry->fresh, "no freshness without continuous selection");
    }
    f.service.Deactivate();
    require(!f.context.edit_sink, "selection sink released");
  }
  for (int mode = 0; mode < 11; ++mode) {
    EditFixture f;
    auto &s = f.context.store;
    apply(f, "（）", 3);
    const auto pair = s.text;
    if (mode == 1) {
      --s.caret;
      --s.selection_start;
    }
    if (mode == 2)
      f.service.OnSetFocus(FALSE);
    if (mode == 3)
      f.claim('A');
    if (mode == 4)
      f.context.refuse_sync = true;
    if (mode == 5) {
      f.press(VK_BACK);
      require(s.text == pair, "K without T has no pair deletion");
      continue;
    }
    const bool claim = f.claim(VK_BACK);
    require(s.text == pair, "T never writes");
    if (mode >= 1 && mode <= 4) {
      require(!claim && !f.entry->fresh, "ineligible T drops pair");
      continue;
    }
    require(claim && f.entry->fresh && f.entry->fresh->claimed, "synchronous T claim");
    if (mode == 6) {
      f.claim('B');
      require(!f.entry->fresh && s.text == pair, "abandoned T");
      continue;
    }
    if (mode == 7)
      f.context.refuse_sync = f.context.refuse_async = true;
    if (mode == 8)
      s.refuse_write = true;
    if (mode == 9)
      s.selection_start = 0;
    if (mode == 10) {
      s.text = L"prefix😀";
      s.selection_start = s.caret = s.text.size();
    }
    require(f.press(VK_BACK) && !f.entry->fresh, "K settles once");
    if (mode == 7 || mode == 8)
      require(s.text == pair && f.entry->backspace_losses == 1 && !f.context.grant_one() &&
                  f.entry->semantic.pending().empty(),
              "refused K records loss without retry");
    else if (mode == 9)
      require(s.text == L"）", "ordinary selection deletion");
    else if (mode == 10)
      require(s.text == L"prefix", "ordinary surrogate deletion");
    else {
      require(s.text == L"prefix" && s.writes == 2 && s.undo.back() == pair,
              "single edit undo restores pair");
      BOOL eaten = FALSE;
      f.service.OnTestKeyDown(&f.context, VK_BACK, 1L << 30, &eaten);
      require(!eaten && !f.entry->fresh && s.writes == 2, "held Backspace has no second pair");
      s.text = s.undo.back();
      s.undo.pop_back();
      require(s.text == pair, "fixture Undo one step");
    }
  }
}

void arrow_echoes() {
  using Shape = EditFixture::Callbacks;
  static unsigned left, right;
  for (auto shape : {Shape::Test, Shape::Key, Shape::Both, Shape::RepeatedTest}) {
    for (bool marked : {false, true}) {
      EditFixture f;
      auto &s = f.context.store;
      f.entry->semantic.fixture_motion_client();
      f.service.fixture_conditions = {true,
                                      true,
                                      true,
                                      true,
                                      false,
                                      reinterpret_cast<HWND>(f.entry),
                                      reinterpret_cast<HWND>(&f)};
      left = right = 0;
      f.service.fixture_send = [](INPUT *events, UINT count) {
        require(count == 2, "whole arrow");
        if (events->ki.wVk == VK_LEFT)
          ++left;
        else if (events->ki.wVk == VK_RIGHT)
          ++right;
        return count;
      };
      auto commit = [&](const char *text, bool opening, const char *mark) {
        auto &core = f.entry->semantic.core();
        auto key = core.own(Kind::Effect, true);
        require(key && core.propose_effect(*key, 0) == Result::Accepted, "nested effect");
        BackendOperation op{BackendOperation::Type::CommitText, text};
        op.pair_left = opening;
        op.pass_over = mark;
        SemanticDecision d;
        d.frontend.push_back({op, *key});
        f.service.fixture_enqueue(*f.entry, d);
        f.service.apply_frontend(*f.entry, 1);
        f.service.fixture_pump();
      };
      commit("（）", true, "");
      require(left == 1, "outer Left");
      f.echo_arrow(VK_LEFT, shape, marked);
      require(f.service.fixture_open().next(L'）'), "own Left keeps outer pair");
      s.selection_start = --s.caret;
      commit("“”", true, "”");
      require(left == 2, "inner Left");
      f.echo_arrow(VK_LEFT, shape, marked);
      s.selection_start = --s.caret;
      commit("abc", false, "");
      commit("“”", true, "”");
      require(right == 1, "inner Right");
      f.echo_arrow(VK_RIGHT, shape, marked);
      require(f.service.fixture_open().next(L'）'), "own Right keeps outer pair");
      s.selection_start = ++s.caret;
      commit("）", false, "）");
      require(right == 2 && left == 2 && s.writes == 3 && s.text == L"prefix（“abc”）" &&
                  !f.service.fixture_open().active(),
              "one Right per pair and no extra mark");
      f.echo_arrow(VK_RIGHT, shape, marked);
    }
  }
}

void arrow_boundaries() {
  using Motion = tsf::PairMotion;
  using Result = Motion::Result;
  enum Case {
    None,
    Refused,
    Waiting,
    Repaired,
    Released,
    Other,
    Focus,
    Context,
    Timeout,
    Replaced,
    Repeat,
    Keypad,
    Earlier
  };
  constexpr LPARAM extended = 1L << 24;
  for (auto scenario : {None, Refused, Waiting, Repaired, Released, Other, Focus, Context, Timeout,
                        Replaced, Repeat, Keypad, Earlier}) {
    EditFixture f;
    f.entry->semantic.fixture_motion_client();
    auto &motion = f.service.fixture_pair_motion();
    auto &facts = f.service.fixture_conditions;
    auto origin = motion.begin();
    origin.focus = reinterpret_cast<HWND>(f.entry);
    origin.foreground = reinterpret_cast<HWND>(&f);
    facts = {true, true, true, true, false, origin.focus, origin.foreground};
    const Key key{f.entry->semantic.core().binding(), 1};
    if (scenario == Earlier) {
      f.stamp_message();
      // The message is already out of the queue when the send occurs.
      while (GetTickCount() == static_cast<DWORD>(GetMessageTime()))
        Sleep(1);
    }
    if (scenario != None) {
      const auto now = GetTickCount64() - (scenario == Timeout ? Motion::limit_ms : 0);
      motion.watch({origin, f.entry, f.entry->generation, key, L'）'});
      require(motion.settle(f.entry, f.entry->generation, key, true, now), "ready to send");
      const auto result =
          motion.pump([&] { return now; }, [&](const auto &) { return facts; },
                      [&](INPUT *, UINT count) {
                        require(scenario != Waiting, "pending input prevents send");
                        return scenario == Refused ? 0u : scenario == Repaired ? 1u : count;
                      },
                      [&] { return scenario == Waiting; });
      require(result == (scenario == Waiting    ? Result::Input
                         : scenario == Refused  ? Result::Failed
                         : scenario == Repaired ? Result::Released
                                                : Result::Sent),
              "expected send result");
    }
    if (scenario != Earlier)
      f.stamp_message();
    const auto previous = SetMessageExtraInfo(0);
    auto &pairs = f.service.fixture_open();
    auto track = [&] {
      pairs.push(f.entry, f.entry->generation, key.binding, facts.focus, facts.foreground, L'）');
    };
    track();
    if (scenario == Released || scenario == Repaired) {
      f.echo_arrow(VK_LEFT, EditFixture::Callbacks::RepeatedTest);
      require(pairs.active(), "accepted press and its release preserve tracking");
    } else if (scenario == Other) {
      f.claim(VK_SPACE);
      require(pairs.active(), "text preserves the pair but expires the arrow");
    } else if (scenario == Focus) {
      f.service.OnSetFocus(FALSE);
      f.service.OnSetFocus(TRUE);
      track();
    } else if (scenario == Context) {
      ++f.entry->generation;
      track();
    } else if (scenario == Replaced) {
      motion.begin();
    }
    BOOL eaten = FALSE;
    const LPARAM flags = scenario == Keypad ? 0 : extended | (scenario == Repeat ? 1L << 30 : 0);
    require(f.service.OnTestKeyDown(&f.context, VK_LEFT, flags, &eaten) == S_OK && !eaten &&
                !pairs.active(),
            "user Left ends tracking");
    SetMessageExtraInfo(previous);
  }
}

void native_inside_pair() {
  for (const auto key : {VK_LEFT, VK_RIGHT, VK_UP, VK_DOWN, VK_HOME, VK_END, VK_RETURN, VK_ESCAPE,
                         VK_TAB, VK_DELETE, VK_INSERT, VK_CONTROL, VK_MENU, VK_F2}) {
    EditFixture f;
    f.entry->semantic.fixture_motion_client();
    auto &open = f.service.fixture_open();
    open.push(f.entry, f.entry->generation, f.entry->semantic.core().binding(), GetFocus(),
              GetForegroundWindow(), L'）');
    f.claim(key);
    require(!open.active(), "editing, shortcut or navigation ends the pair");
  }
  for (int mode = 0; mode < 4; ++mode) {
    EditFixture f;
    f.entry->semantic.fixture_motion_client();
    auto &open = f.service.fixture_open();
    open.push(f.entry, f.entry->generation, f.entry->semantic.core().binding(), GetFocus(),
              GetForegroundWindow(), L'）');
    if (mode == 3) {
      f.service.OnSetFocus(FALSE);
      require(!open.active(), "focus ends pair");
      continue;
    }
    if (mode != 2)
      require(!f.claim(VK_SPACE) && !f.claim(VK_SPACE), "repeated T without dispatch");
    if (mode != 0)
      require(!f.press(VK_SPACE), "application character");
    require(open.active(), "native character keeps pair");
    require(!f.claim(VK_BACK) && !f.claim(VK_BACK) && open.active(),
            "repeated application Backspace counts only once");
    open.backspace();
    require(!open.active(), "one character in every callback shape");
  }
  {
    EditFixture f;
    const auto reads = f.context.store.selection_reads;
    require(!f.claim(VK_BACK) && f.context.store.selection_reads == reads,
            "no selection read without a fresh pair");
    auto &open = f.service.fixture_open();
    auto bind = f.entry->semantic.core().binding();
    open.push(f.entry, f.entry->generation, bind, nullptr, nullptr, L'）');
    ++bind.epoch;
    open.check(f.entry, f.entry->generation, bind, nullptr, nullptr);
    require(!open.active(), "reconnect invalidates the original pair");
  }
}

void pass_motion() {
  using Motion = tsf::PairMotion;
  static unsigned presses, repairs, accepted;
  static bool release_ok;
  auto run = [](int mode, std::wstring_view pair, const char *commit, const char *mark,
                bool report_end = false) {
    const bool quote = std::string_view(commit) != mark;
    const bool opening = quote && (mode == 4 || mode == 7);
    EditFixture f;
    auto &s = f.context.store;
    auto &motion = f.service.fixture_pair_motion();
    auto origin = motion.begin();
    origin.focus = reinterpret_cast<HWND>(f.entry);
    origin.foreground = reinterpret_cast<HWND>(&f);
    auto &facts = f.service.fixture_conditions;
    facts = {true, true, true, true, false, origin.focus, origin.foreground};
    auto &open = f.service.fixture_open();
    s.text += pair;
    ++s.caret;
    s.selection_start = s.caret;
    presses = repairs = 0;
    accepted = mode == 1 ? 0 : mode == 2 || mode == 3 ? 1 : 2;
    release_ok = mode != 3;
    f.service.fixture_send = [](INPUT *events, UINT count) -> UINT {
      require(events->ki.wVk == VK_RIGHT && events->ki.dwExtraInfo == Motion::marker,
              "marked right only");
      if (count == 1) {
        require((events->ki.dwFlags & KEYEVENTF_KEYUP) != 0, "only release repaired");
        ++repairs;
        return release_ok;
      }
      ++presses;
      return accepted;
    };
    const auto key = f.queue(Kind::Effect, commit, 0, {}, mark, true);
    open.push(f.entry, f.entry->generation, key.binding, origin.focus, origin.foreground,
              pair.back());
    motion.watch({origin, f.entry, f.entry->generation, key, pair.back(), true});
    if (mode == 4)
      s.text.back() = L'x';
    if (mode == 5)
      s.unreadable = true;
    if (mode == 19)
      s.empty_read = true;
    if (mode == 6)
      s.caret = s.selection_start = s.text.size();
    s.report_end = report_end;
    if (mode == 7)
      --s.selection_start;
    if (mode == 8)
      f.service.fixture_input = true;
    f.service.apply_frontend(*f.entry, 1);
    if (opening) {
      require(motion.target() && !motion.target()->right && s.writes == 1 &&
                  s.text.substr(s.caret - 2, 2) == pair,
              "first mismatch opens a new quote pair");
      return;
    }
    if (mode >= 9) {
      require(motion.waiting_right() && !s.writes && !presses &&
                  f.entry->semantic.pending().size() == 1,
              "waiting owns the FIFO head");
      facts.modifiers = true;
      f.service.fixture_pump();
      require(!s.writes && !presses && motion.waiting_right(), "Shift waits");
      facts.modifiers = false;
      switch (mode) {
      case 10:
        f.claim(VK_F2);
        require(s.writes == 1 && !presses && f.entry->semantic.pending().empty(),
                "drain the blocked close before returning the next key test");
        break;
      case 11:
        f.service.OnSetFocus(FALSE);
        break;
      case 12:
        facts.same_context = false;
        break;
      case 13:
        facts.class_matches = false;
        break;
      case 14:
        facts.idle = false;
        break;
      case 15:
        facts.foreground = nullptr;
        break;
      case 16:
        f.context.refuse_sync = true;
        break;
      case 17:
        f.context.refuse_sync = f.context.refuse_async = true;
        break;
      case 21: {
        const auto expired = *motion.target();
        motion.cancel();
        auto next = motion.begin();
        next.focus = origin.focus;
        next.foreground = origin.foreground;
        motion.watch({next, f.entry, f.entry->generation, expired.key, expired.closing, true});
        require(motion.settle(f.entry, f.entry->generation, key, true,
                              GetTickCount64() - Motion::limit_ms),
                "expire while Shift held");
        facts.modifiers = true;
        break;
      }
      case 20: {
        // Simulate a link moving under the same context and binding.
        auto stale = *motion.target();
        ++stale.source.connection_generation;
        motion.watch(stale);
        break;
      }
      case 18:
        f.service.Deactivate();
        f.context.grant_one();
        require(!presses && !s.writes, "teardown retires pending right without replay");
        return;
      case 22:
        s.text.back() = L'x';
        break;
      }
    }
    f.service.fixture_pump();
    f.context.grant_one();
    f.service.fixture_pump();
    const bool attempt = mode <= 3 || mode == 5 || mode == 6 || mode == 9 || mode == 19;
    const bool passed = attempt && accepted;
    require(presses == unsigned(attempt) && repairs == unsigned(attempt && accepted == 1) &&
                s.writes == unsigned(!passed && mode != 17) && !motion.target() &&
                f.entry->semantic.pending().empty() &&
                f.entry->recovery.counts().lost == unsigned(mode == 17),
            "one outcome through the original FIFO including recovery");
    if (mode == 6 || report_end)
      require(!open.active() && s.text == L"prefix" + std::wstring(pair) +
                                              (passed ? L"" : std::wstring(1, pair.back())),
              "reported end: pass once or write only the close");
    if (quote && !passed && mode != 17)
      require(s.text.size() == 9 && s.text[7] == pair.back() && !open.active(),
              "an armed quote falls back to just the closing mark");
  };
  for (int mode = 0; mode < 23; ++mode) {
    run(mode, L"（）", "）", "）");
    run(mode, L"“”", "“”", "”");
    run(mode, L"‘’", "‘’", "’");
  }
  for (int mode : {9, 10, 11, 21}) { // release, next key, focus loss, timeout
    run(mode, L"（）", "）", "）", true);
    run(mode, L"“”", "“”", "”", true);
    run(mode, L"‘’", "‘’", "’", true);
  }
  tsf::OpenPairs open;
  auto push = [&](wchar_t mark) { open.push(&open, 1, {1, 1, 1}, nullptr, nullptr, mark); };
  push(L'）');
  open.add(L"a中");
  push(L'】');
  open.add(L"xy");
  open.backspace();
  require(open.next(L'】'), "inner active");
  open.pass();
  for (int i = 0; i < 5; ++i)
    open.backspace();
  require(open.next(L'）'), "nested width and erased text");
  open.backspace();
  require(!open.active(), "opening deleted");
  for (const auto *text :
       {L"😀", L"a\u0301", L"\r", L"\t", L"\u200d", L"\u200e", L"\u202e", L"\u2067", L"\u302a"}) {
    push(L'）');
    open.add(text);
    require(!open.active(), "uncertain deletion ends tracking");
  }
}

void reported_end(const char *commit, const char *mark, std::wstring expected) {
  static unsigned sends;
  for (bool motion : {false, true}) {
    for (bool candidate : {false, true}) {
      EditFixture f;
      auto &s = f.context.store;
      if (candidate)
        f.start_old_preedit();
      const auto writes = s.writes;
      auto &facts = f.service.fixture_conditions;
      facts = {true,
               true,
               true,
               true,
               false,
               reinterpret_cast<HWND>(f.entry),
               reinterpret_cast<HWND>(&f)};
      sends = 0;
      f.service.fixture_send = [](INPUT *events, UINT count) {
        require(events->ki.wVk == VK_RIGHT && count == 2, "candidate Right only");
        ++sends;
        return count;
      };
      const auto key = f.queue(Kind::Effect, candidate ? mark : commit, 0, {}, mark, motion);
      if (candidate) {
        f.queue(Kind::State, "");
        if (motion) {
          auto &pending = f.service.fixture_pair_motion();
          auto origin = pending.begin();
          origin.focus = facts.focus;
          origin.foreground = facts.foreground;
          f.service.fixture_open().push(f.entry, f.entry->generation, key.binding, facts.focus,
                                        facts.foreground, expected.back());
          pending.watch({origin, f.entry, f.entry->generation, key, expected.back(), true});
        }
      }
      f.service.apply_frontend(*f.entry, 1);
      f.service.fixture_pump();
      f.service.fixture_pump();
      const bool pass = motion && candidate;
      const auto typed = candidate ? std::wstring(1, expected.back()) : expected;
      require(sends == unsigned(pass) &&
                  s.writes == writes + unsigned(candidate) + unsigned(!pass) &&
                  !f.service.fixture_open().active() && f.entry->semantic.pending().empty() &&
                  !f.entry->composition && s.text == (pass ? L"prefix" : L"prefix" + typed),
              "end needs a tracked motion pair");
    }
  }
}

void candidate_close() {
  static unsigned sends;
  for (bool motion : {false, true}) {
    for (int mode = 0; mode < 7; ++mode) {
      EditFixture f;
      auto &s = f.context.store;
      s.text += L"】";
      f.queue(Kind::State, "old");
      require(f.service.apply_frontend(*f.entry, 1) == 1 && s.text == L"prefixold】",
              "candidate projection before closing mark");
      sends = 0;
      if (motion) {
        auto &facts = f.service.fixture_conditions;
        facts = {true,
                 true,
                 true,
                 true,
                 false,
                 reinterpret_cast<HWND>(f.entry),
                 reinterpret_cast<HWND>(&f)};
        f.service.fixture_send = [](INPUT *events, UINT count) {
          require(events->ki.wVk == VK_RIGHT, "only Right after cleanup");
          ++sends;
          return count;
        };
        f.entry->semantic.fixture_motion_client();
        f.service.fixture_open().push(f.entry, f.entry->generation,
                                      f.entry->semantic.core().binding(), facts.focus,
                                      facts.foreground, L'】');
      }
      auto &core = f.entry->semantic.core();
      auto effect = core.own(Kind::Effect, true);
      require(effect && core.propose_effect(*effect, 0) == Result::Accepted, "closing candidate");
      auto reset = core.own(Kind::State, true);
      require(reset.has_value(), "candidate update");
      SemanticDecision d;
      BackendOperation close{BackendOperation::Type::CommitText, "】"};
      close.pass_over = close.text;
      d.frontend.push_back({close, *effect});
      d.frontend.push_back({{BackendOperation::Type::SetPreedit, mode == 3 ? "new" : ""}, *reset});
      f.service.fixture_enqueue(*f.entry, d);
      s.refuse_write = mode == 1;
      f.context.composition.refuse_end = mode == 2;
      if (mode == 4)
        s.text.back() = L'x';
      f.service.fixture_input = mode == 5;
      f.service.apply_frontend(*f.entry, 1);
      if (mode == 6 && motion) {
        require(f.service.fixture_pair_motion().waiting_right(), "wait after clearing preedit");
        auto stale = *f.service.fixture_pair_motion().target();
        ++stale.source.host_incarnation;
        f.service.fixture_pair_motion().watch(stale);
      }
      f.service.fixture_pump();
      f.service.fixture_pump();
      const bool passed = mode == 0 || (!motion && mode >= 5);
      require(sends == unsigned(passed && motion) && f.entry->semantic.pending().empty(),
              "candidate effect and update settle once");
      const auto expected = passed      ? L"prefix】"
                            : mode == 3 ? L"prefix】new】"
                            : mode == 4 ? L"prefix】x"
                                        : L"prefix】】";
      require(s.text == expected && bool(f.entry->composition) == (mode == 3),
              "candidate replacement stays at original site");
      if (passed && !motion)
        require(s.caret == s.text.size(), "direct candidate moved past existing mark");
    }
  }
}

void paired_commit() {
  candidate_close();
  native_inside_pair();
  arrow_echoes();
  arrow_boundaries();
  pass_motion();
  reported_end("）", "）", L"）");
  reported_end("“”", "”", L"“”");
  reported_end("‘’", "’", L"‘’");
  pair_edits();
  pair_motion();
  for (bool composing : {false, true}) {
    EditFixture f;
    auto &store = f.context.store;
    if (composing)
      f.start_old_preedit();
    else
      store.selection_start = 3;
    f.queue(Kind::Effect, "😀（）", 0, 7);
    require(f.service.apply_frontend(*f.entry, 1) == 1 &&
                store.text == (composing ? L"prefix😀（）" : L"pre😀（）") &&
                store.caret == store.text.size() - 1 && store.selection_start == store.caret &&
                !f.entry->composition, "replace selection or composition and count UTF-16 units");
  }
  EditFixture delayed;
  delayed.queue(Kind::Effect, "word");
  delayed.queue(Kind::Effect, "（）", 0, 3);
  delayed.service.schedule_async_pump(*delayed.entry);
  delayed.queue(Kind::Effect, "next");
  require(delayed.context.store.writes == 0 && delayed.context.grant_one() &&
              delayed.context.store.text == L"prefixword（next）" &&
              delayed.context.store.writes == 3 && !delayed.context.grant_one(),
          "one delayed session sets the caret before the next record");

  EditFixture failed;
  failed.context.store.refuse_selection = true;
  failed.queue(Kind::Effect, "（）", 0, 3);
  require(failed.service.apply_frontend(*failed.entry, 1) == 1 &&
              failed.service.apply_frontend(*failed.entry, 1) == 0 &&
              failed.context.store.text == L"prefix（）" && failed.context.store.writes == 1 &&
              failed.context.store.refused_carets == 1 && failed.entry->semantic.pending().empty() &&
              failed.entry->semantic.core().records().back().terminal == Terminal::Applied &&
              failed.entry->recovery.counts().lost == 0, "selection refusal cannot replay a commit");
  std::cout << "caret refusals=" << failed.context.store.refused_carets << '\n';

  EditFixture denied;
  denied.context.refuse_async = true;
  const auto key = denied.queue(Kind::Effect, "（）", 0, 3);
  auto &pending = denied.service.fixture_pair_motion();
  auto origin = pending.begin();
  origin.focus = origin.foreground = reinterpret_cast<HWND>(&denied);
  pending.watch({origin, denied.entry, denied.entry->generation, key});
  denied.service.schedule_async_pump(*denied.entry, key.sequence);
  require(!pending.settle(denied.entry, denied.entry->generation, key, true, 0),
          "double refusal retires the motion");
  require(denied.entry->recovery.counts().lost == 1 && denied.entry->semantic.pending().empty() &&
              denied.context.store.writes == 0, "one refused commit loses exactly one record");
}

void commit_after_refused_state(bool has_old_composition) {
  EditFixture f;
  if (has_old_composition) {
    f.start_old_preedit();
    f.context.store.refuse_write = true;
  } else {
    f.context.refuse_start = true;
  }
  const auto state = f.queue(Kind::State, "never");
  f.queue(Kind::Effect, "final", state.sequence);
  require(f.service.apply_frontend(*f.entry, 1) == 1 &&
              f.context.store.text == L"prefixfinal" && f.entry->semantic.pending().empty(),
          "dependent commit applies after the failed preedit");
  require(f.context.insertions == (has_old_composition ? 0u : 1u) &&
              f.context.composition.ended == (has_old_composition ? 1u : 0u),
          "commit uses the actual composition or selection");
  require(f.entry->recovery.counts().lost == 1, "one refused preedit counted");
}

void commit_cleanup() {
  for (bool fail_end : {false, true}) {
    EditFixture f;
    f.start_old_preedit();
    f.context.store.mismatch = true;
    f.context.composition.refuse_end = fail_end;
    const auto committed = f.queue(Kind::Effect, "final");
    f.queue(Kind::State, "next");
    const auto applied = f.service.apply_frontend(*f.entry, 1);
    if (fail_end) {
      require(applied == 1 && f.entry->cleanup.pending() && f.context.store.text == L"prefixfinal",
              "pending end cleanup leaves a successful commit applied");
      require(f.entry->semantic.core().records().at(1).key == committed &&
                  f.entry->semantic.core().records().at(1).terminal == Terminal::Applied,
              "failed end cannot make a successful write uncertain");
      require(f.context.grant_one() && !f.entry->cleanup.pending(), "cleanup actually ended");
      require(f.context.grant_one(), "cleanup resumed the existing pump");
    } else {
      require(applied == 2, "mismatched readback still allows the next preedit");
    }
    require(f.context.store.text == L"prefixfinalnext" && f.context.composition.ended == 1,
            "new preedit leaves committed text intact");
  }
}

void refused_selection(bool fail_get_range) {
  for (const bool fail_end : {false, true}) {
    EditFixture f;
    auto &c = f.context;
    c.store.selection_start = 2;
    c.composition.refuse_range = fail_get_range;
    c.store.refuse_write = !fail_get_range;
    c.composition.refuse_end = fail_end;
    const auto state = f.queue(Kind::State, "never");
    require(f.service.apply_frontend(*f.entry, 1) == 0 && c.store.text == L"prefix" &&
                c.store.writes == 0 && f.entry->recovery.counts().lost == 1,
            "a failed first write leaves the selection untouched and settles the STATE");
    require((f.entry->composition != nullptr) == fail_end &&
                f.entry->cleanup.pending() == fail_end &&
                (!fail_end || f.entry->cleanup_preserves_text),
            "detach immediately or retain a text-preserving cleanup");
    // An empty preedit is the document operation from Escape. F2 exercises
    // the same rejection cleanup used for forwarded keys with a live range.
    f.queue(Kind::State, "");
    (void)f.press(VK_F2);
    if (fail_end)
      require(c.grant_one(), "grant the retained cleanup");
    require(c.grant_one() && !c.grant_one() && f.entry->semantic.pending().empty() &&
                !f.entry->composition &&
                c.store.text == L"prefix" && c.store.writes == 0,
            "empty preedit and rejection cleanup preserve selected text");
    f.queue(Kind::Effect, "final", state.sequence);
    require(f.service.apply_frontend(*f.entry, 1) == 1 && c.store.text == L"prfinal" &&
                c.insertions == 1 && c.store.writes == 1 && c.composition.ended == 1 &&
                f.entry->semantic.pending().empty(),
            "later commit replaces the selection exactly once");
  }
}

void external_termination(bool preserves_text) {
  EditFixture f;
  auto &c = f.context;
  f.start_old_preedit();
  if (preserves_text) {
    c.composition.refuse_end = true;
    f.queue(Kind::Effect, "final");
    require(f.service.apply_frontend(*f.entry, 1) == 1, "commit before failed end applied");
  } else {
    c.refuse_sync = true;
    (void)f.press(VK_F2); // Forward requests cleanup, even if pending cleanup blocks native PASS.
  }
  require(f.entry->cleanup.pending() && f.entry->cleanup_preserves_text == preserves_text,
          "expected cleanup intent is pending");
  const auto first = f.queue(Kind::Effect, "one");
  if (preserves_text)
    f.queue(Kind::Effect, "two");
  require(SUCCEEDED(f.service.OnCompositionTerminated(1, &c.composition)) &&
              !f.entry->composition && !f.entry->cleanup.pending(),
          "external callback detaches the range and reconciles cleanup");
  if (preserves_text) {
    require(f.entry->semantic.pending().size() == 2 && c.store.text == L"prefixfinal" &&
                c.grant_one() && c.grant_one() && !c.grant_one() &&
                c.store.text == L"prefixfinalonetwo" && c.insertions == 2 &&
                f.entry->recovery.counts().lost == 0,
            "external preserving cleanup resumes FIFO after keeping committed text");
  } else {
    const auto &records = f.entry->semantic.core().records();
    require(std::any_of(records.begin(), records.end(), [&](const Record &record) {
              return record.key == first && record.terminal == Terminal::Cancelled;
            }) && f.entry->semantic.pending().empty() &&
                f.entry->recovery.counts().lost == 1 && c.grant_one() && !c.grant_one() &&
                c.store.text == L"prefixold" && c.store.writes == 1 && c.insertions == 0,
            "external clearing cleanup cancels the commit without a selection write");
  }
}

void async_order() {
  EditFixture f;
  f.context.refuse_sync = true;
  f.queue(Kind::Effect, "first");
  f.service.schedule_async_pump(*f.entry);
  require(f.press(VK_SPACE), "forwarded space queues behind the admitted work");
  require(f.press('B'), "character routes once behind admitted work");
  require(f.press(VK_F2), "non-character is eaten while the one drain is refused");
  require(f.entry->semantic.pending().size() == 3 && f.context.store.text == L"prefix" &&
              f.context.write_sync_requests == 1 && f.context.write_async_requests == 1,
          "one async session and one sync drain cover the waiting burst");
  require(f.context.grant_one() && !f.context.grant_one(), "one pump drained all queued work");
  require(f.context.store.text == L"prefixfirst b" && f.context.store.writes == 3,
          "original commit, forwarded space and preedit each wrote once in order");
  f.context.refuse_sync = false;
  require(!f.press(VK_F2), "non-character passes once clear");
  require(f.context.store.text == L"prefixfirst " && f.context.composition.ended == 1,
          "pass clears the live preedit and preserves committed text");

  EditFixture state_only;
  state_only.context.refuse_sync = true;
  state_only.queue(Kind::State, "pending");
  state_only.service.schedule_async_pump(*state_only.entry);
  require(!state_only.claim(VK_F5) && !state_only.press(VK_F5) &&
              state_only.context.write_sync_requests == 0,
          "T and K allow F5 with state-only waiting work");

  EditFixture policy;
  policy.context.refuse_sync = true;
  policy.context.keyboard_disabled = true;
  const auto earlier = policy.queue(Kind::Effect, "earlier");
  policy.service.schedule_async_pump(*policy.entry);
  require(policy.claim(VK_F5) && policy.press('A'), "the same effect barrier applies at T and K");
  require(policy.entry->semantic.core().records().size() == 1 &&
              policy.entry->semantic.pending().size() == 1 &&
              policy.entry->semantic.pending().front().key == earlier &&
              policy.context.write_sync_requests == 1 && policy.context.store.writes == 0,
          "a policy-denied character creates no record and performs no write");
  require(policy.context.grant_one() && policy.context.store.text == L"prefixearlier" &&
              !policy.press('A'), "denied character passes once earlier work clears");

  EditFixture refused;
  refused.context.store.refuse_all_writes = true;
  for (int i = 0; i < 4; ++i)
    require(refused.press('A'), "write-refused character dispatched");
  require(refused.context.write_sync_requests == 4 && refused.context.write_async_requests == 0 &&
              refused.entry->recovery.counts().lost == 4 &&
              refused.entry->semantic.pending().empty(),
          "each permanent refusal is attempted once and counted");

  EditFixture denied;
  denied.context.refuse_sync = denied.context.refuse_async = true;
  require(denied.press('A') && denied.entry->recovery.counts().lost == 1 &&
              denied.entry->semantic.pending().empty(),
          "both denied requests retire their work");

  EditFixture departing;
  departing.context.refuse_sync = true;
  require(departing.press('A') && departing.entry->semantic.pending().size() == 1,
          "teardown fixture has admitted waiting work");
  auto held_entry = departing.service.hold_entry(departing.entry);
  departing.service.Deactivate();
  require(held_entry->recovery.counts().lost == 1 && held_entry->semantic.pending().empty() &&
              departing.context.grant_one() && departing.context.store.writes == 0,
          "teardown accounts for queued work and fences the late grant");
}
} // namespace

bool run_tsf_edit_case(std::string_view name) {
  if (name == "commit_after_refused_preedit")
    commit_after_refused_state(true);
  else if (name == "commit_after_refused_start")
    commit_after_refused_state(false);
  else if (name == "commit_cleanup")
    commit_cleanup();
  else if (name == "refused_selection_settext")
    refused_selection(false);
  else if (name == "refused_selection_getrange")
    refused_selection(true);
  else if (name == "termination_preserving_cleanup")
    external_termination(true);
  else if (name == "termination_clearing_cleanup")
    external_termination(false);
  else if (name == "paired_commit")
    paired_commit();
  else if (name == "async_order")
    async_order();
  else
    return false;
  return true;
}
} // namespace fusion::test
