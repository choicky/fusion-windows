#include "tsf_edit_fixture.hpp"
#include <iostream>
#include <vector>

namespace fusion::test {
namespace {
void pair_motion() {
  using Motion = tsf::PairLeft;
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
  auto watch = [&] {
    auto origin = motion.begin();
    origin.focus = window;
    origin.foreground = root;
    motion.watch({origin, &entry, 1, effect});
  };
  ULONGLONG now = 0;
  unsigned calls = 0;
  UINT sent = 2;
  Motion::Conditions good{true, true, true, true, false, window, root};
  auto facts = good;
  auto pump = [&] {
    return motion.pump([&] { return now; }, [&](const auto &) { return facts; },
                       [&](INPUT(&events)[2]) {
                         for (int i = 0; i < 2; ++i)
                           require(events[i].type == INPUT_KEYBOARD &&
                                       events[i].ki.wVk == VK_LEFT &&
                                       events[i].ki.dwExtraInfo == Motion::marker &&
                                       events[i].ki.dwFlags ==
                                           DWORD(KEYEVENTF_EXTENDEDKEY | (i ? KEYEVENTF_KEYUP : 0)),
                                   "one marked extended Left down/up");
                         ++calls;
                         return sent;
                       });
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
  constexpr R reasons[] = {R::Context, R::Queue, R::Composition, R::Class,
                           R::Focus, R::Foreground, R::Cancelled, R::Timeout};
  for (int condition = 0; condition < 8; ++condition) {
    watch();
    applied();
    facts.modifiers = true;
    require(pump() == Motion::Result::Wait, "modifier defers without blocking");
    facts = good;
    switch (condition) {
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
    require(pump() == (condition == 6 ? R::None : reasons[condition]), "pump reason");
    facts = good;
    require(pump() == R::None, "terminal outcome is consumed");
    reported(reasons[condition]);
    require(calls == 1, "recheck every condition after wait, never retry a cancellation");
  }
  watch();
  applied();
  facts.modifiers = true;
  pump();
  now += Motion::limit_ms - 1;
  facts = good;
  pump();
  require(calls == 2, "modifier release in time");
  reported(R::Sent);
  watch();
  applied();
  facts.modifiers = true;
  require(pump() == R::Wait, "wait before late release");
  now += Motion::limit_ms + 1;
  facts = good;
  require(pump() == R::Timeout && calls == 2, "release just after deadline");
  reported(R::Timeout);
  watch();
  applied();
  const auto reentered = motion.pump([&] { return now; }, [&](const auto &) {
    motion.cancel();
    return good;
  }, [&](auto &) { ++calls; return 2u; });
  require(reentered == R::Cancelled && calls == 2, "reentrant cancellation during checks");
  reported(R::Cancelled);
  watch();
  applied();
  watch();
  reported(R::Cancelled);
  applied();
  pump();
  require(calls == 3, "second pair cancels first pending motion");
  reported(R::Sent);
  for (sent = 0; sent < 2; ++sent) {
    watch();
    applied();
    require(pump() == Motion::Result::Failed, "failed or partial");
    pump();
    reported(R::Failed);
  }
  require(calls == 5, "never retry the send");

  // The application ends composition before the asynchronous grant arrives.
  {
    EditFixture f;
    f.start_old_preedit();
    auto &pending = f.service.fixture_pair_left();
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
    auto &pending = f.service.fixture_pair_left();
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
        [&](auto &) {
          ++attempts;
          return 2u;
        });
    require(attempts == unsigned(outcome == 0 || outcome == 2 || outcome == 3),
            "accepted write suffices despite readback or caret refusal, unless cancelled");
  }

  // A real effect barrier would claim an ordinary arrow. The marked one must
  // leave it, including its pending write, alone in both callback shapes.
  for (bool test_first : {false, true}) {
    EditFixture f;
    f.queue(Kind::Effect, "earlier");
    const auto previous = SetMessageExtraInfo(Motion::marker);
    BOOL eaten = TRUE;
    constexpr LPARAM extended = 1L << 24;
    if (test_first)
      require(f.service.OnTestKeyDown(&f.context, VK_LEFT, extended, &eaten) == S_OK && !eaten,
              "own T passes");
    require(f.service.OnKeyDown(&f.context, VK_LEFT, extended, &eaten) == S_OK && !eaten &&
                f.service.OnTestKeyUp(&f.context, VK_LEFT, extended, &eaten) == S_OK && !eaten &&
                f.service.OnKeyUp(&f.context, VK_LEFT, extended, &eaten) == S_OK && !eaten,
            "own K and releases pass");
    SetMessageExtraInfo(previous);
    require(!f.context.store.writes && f.entry->semantic.pending().size() == 1 && f.claim(VK_LEFT),
            "real arrow still sees barrier");
  }
}

void paired_commit() {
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
  auto &pending = denied.service.fixture_pair_left();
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
