#include "mock.hpp"
#include "tsf/key_recovery.hpp"
#include "tsf/observation.hpp"
#include "tsf/orchestration.hpp"
#include "tsf/semantic.hpp"
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
using namespace fusion;
using namespace fusion::test;
using namespace fusion::tsf;
namespace {
const Record &record(const Core &core, Key key) {
  for (const auto &r : core.records())
    if (r.key == key)
      return r;
  throw std::runtime_error("missing record");
}
void routing() {
  for (const bool mapped : {true, false}) {
    MockBackend backend;
    SemanticController semantic(1, 8, backend, 1);
    const auto a = semantic.begin_key({KeyAction::Type::AppendChar, 'a'}, true);
    semantic.settle_state(*a.key, EditResult::AppliedReadback);
    const auto effect = semantic.begin_key({KeyAction::Type::Commit, 0}, true);
    require(semantic.propose_effect(*effect.key) == Result::Accepted, "prior proposed");
    semantic.enqueue_effect(*effect.key, effect.text);
    std::vector<std::string> order;
    int drains = 0, cancellations = 0, current_calls = 0;
    const bool proceed = continue_current_key(
        [&] { return semantic.pass_probe(); },
        [&] {
          ++drains;
          auto ticket = semantic.open_effect(*effect.key);
          require(ticket.has_value(), "prior opens");
          require(semantic.settle_effect(*ticket, EditResult::AppliedReadback) == Result::Accepted,
                  "prior settles");
          order.push_back("prior");
        },
        [&] { ++cancellations; });
    require(proceed && drains == 1 && cancellations == 0, "drain preserves current key");
    if (proceed) {
      ++current_calls;
      const auto current = semantic.begin_key(
          {mapped ? KeyAction::Type::AppendChar : KeyAction::Type::Pass, 'b'}, true);
      order.push_back("current");
      require(current.eaten == mapped, "mapped stays owned, genuine PASS stays unowned");
      if (mapped) {
        require(current.route == SemanticDecision::Route::State && current.text == "b",
                "same current key becomes new preedit, not PASS");
        require(semantic.settle_state(*current.key, EditResult::AppliedReadback) ==
                    Result::Accepted,
                "current settles after prior");
      } else {
        require(current.route == SemanticDecision::Route::Pass && semantic.finish_pass(),
                "genuine PASS remains possible");
      }
    }
    require(current_calls == 1 && order == std::vector<std::string>{"prior", "current"},
            "current neither lost nor duplicated");
  }
  MockBackend backend;
  SemanticController blocked(2, 8, backend, 1);
  const auto effect = blocked.begin_key({KeyAction::Type::AppendChar, 'x'}, true);
  blocked.settle_state(*effect.key, EditResult::AppliedReadback);
  const auto commit = blocked.begin_key({KeyAction::Type::Commit, 0}, true);
  blocked.propose_effect(*commit.key);
  int current_calls = 0, cancellations = 0;
  const bool proceed = continue_current_key([&] { return blocked.pass_probe(); }, [] {},
                                            [&] {
                                              ++cancellations;
                                              const auto cancelled = blocked.cancel_pass_recovery();
                                              require(record(blocked.core(), cancelled).terminal ==
                                                          Terminal::Cancelled,
                                                      "explicit recovery");
                                            });
  if (proceed)
    ++current_calls;
  require(!proceed && current_calls == 0 && cancellations == 1 && !blocked.finish_pass(),
          "refused drain cannot fake PASS or process current key");
}
void cleanup() {
  MockBackend backend;
  SemanticController semantic(1, 8, backend);
  const auto a = semantic.begin_key({KeyAction::Type::AppendChar, 'a'}, true);
  semantic.settle_state(*a.key, EditResult::AppliedReadback);
  const auto rejection = semantic.begin_key({KeyAction::Type::Reject, 0}, true);
  require(rejection.eaten && semantic.raw_buffer().empty(), "owned rejection already settled");
  CleanupIntent work;
  int composition = 0, replacement = 0, edits = 0;
  work.retain(7, &composition);
  const auto serial = work.serial();
  require(work.request(), "sync cleanup requested");
  work.refused(serial); // no DoEditSession on sync admission refusal
  require(work.pending() && work.request(), "intent retained for real async request");
  require(!work.request(), "at most one admitted opportunity");
  auto edit = [&] {
    ++edits;
    return true;
  };
  require(!work.execute(serial, 8, &composition, edit), "generation fence");
  require(!work.execute(serial, 7, &replacement, edit), "composition identity fence");
  const auto result = work.execute(serial, 7, &composition, [&] {
    ++edits;
    require(!work.execute(serial, 7, &composition, edit), "reentrant duplicate fenced");
    semantic.note_composition_terminated();
    return true;
  });
  require(result && *result && edits == 1 && !work.pending(), "one later cleanup executes");
  require(!work.execute(serial, 7, &composition, edit), "late duplicate cannot mutate");
  require(record(semantic.core(), *rejection.key).terminal == Terminal::FailedNoEffect &&
              semantic.raw_buffer().empty(),
          "no semantic resurrection or fake PASS");
  work.retain(7, &replacement);
  require(!work.execute(serial, 7, &replacement, edit), "old serial cannot clear newer intent");
  const auto failed = work.execute(work.serial(), 7, &replacement, [] { return false; });
  require(failed && !*failed && work.pending() && !work.request(),
          "attempted uncertain cleanup is not blindly retried");
  work.reconciled();
  require(!work.pending(), "external termination reconciles failed cleanup");
  work.retain(7, &composition);
  const auto reconciled_failure = work.execute(work.serial(), 7, &composition, [&] {
    work.reconciled(); // real external termination can reenter the attempted cleanup
    return false;
  });
  require(reconciled_failure && !*reconciled_failure && !work.pending(),
          "failed return cannot resurrect externally reconciled cleanup");
}
// R55 A4: the write rule and the bounded hold are pure decisions. They are
// driven with the existing MockBackend/SemanticController fixture: no COM, no
// edit session and no live Host are needed to prove the ledger behaviour.
void recovery_write() {
  using fusion::EditResult;
  using fusion::Result;
  // A successful write with a changed readback is applied, not uncertain.
  require(fusion::tsf::observed_edit(true, false) == EditResult::AppliedReadback,
          "host readback change is not a write failure");
  require(fusion::tsf::observed_edit(false, false) == EditResult::RefusedNoMutation,
          "a failed write stays retryable");
  require(fusion::tsf::observed_edit(true, true) == EditResult::Indeterminate,
          "composition end still owns its own uncertainty");
  MockBackend backend;
  SemanticController semantic(1, 16, backend, 1);
  KeyRecovery recovery;
  const auto first = semantic.begin_key({KeyAction::Type::AppendChar, 'a'}, true);
  require(semantic.settle_state(*first.key, fusion::tsf::observed_edit(true, false)) ==
              Result::Accepted,
          "mismatched STATE settles");
  require(record(semantic.core(), *first.key).terminal == fusion::Terminal::Consumed &&
              semantic.pass_probe() == fusion::Pass::Clear && recovery.held() == 0,
          "a mismatch does not block or hold the next key");
  const auto second = semantic.begin_key({KeyAction::Type::AppendChar, 'b'}, true);
  require(second.eaten && semantic.settle_state(*second.key, EditResult::AppliedReadback) ==
                              Result::Accepted,
          "the next key is processed normally");

  // A refused effect is retried by the same ledger path and applied exactly once.
  MockBackend retry_backend;
  SemanticController retry(2, 16, retry_backend, 1);
  const auto retry_preedit = retry.begin_key({KeyAction::Type::AppendChar, 'a'}, true);
  require(retry.settle_state(*retry_preedit.key, EditResult::AppliedReadback) == Result::Accepted,
          "retry fixture has a consumed STATE dependency");
  const auto commit = retry.begin_key({KeyAction::Type::Commit, 0}, true);
  require(commit.key.has_value(), "commit is owned after a preedit");
  require(retry.propose_effect(*commit.key) == Result::Accepted, "commit proposed");
  retry.enqueue_effect(*commit.key, commit.text);
  const auto refused_ticket = retry.open_effect(*commit.key);
  require(refused_ticket.has_value(), "first opportunity opened");
  require(retry.settle_effect(*refused_ticket, EditResult::RefusedNoMutation) == Result::Accepted &&
              record(retry.core(), *commit.key).terminal == fusion::Terminal::Pending &&
              !retry.pending().empty(),
          "refusal keeps the work queued");
  for (int attempt = 0; attempt < 2; ++attempt) {
    const auto ticket = retry.open_effect(*commit.key);
    require(ticket.has_value(), "retry reopened");
    require(retry.settle_effect(*ticket, EditResult::RefusedNoMutation) == Result::Accepted,
            "repeat refusal");
  }
  const auto applied_ticket = retry.open_effect(*commit.key);
  require(applied_ticket.has_value() &&
              retry.settle_effect(*applied_ticket, EditResult::AppliedReadback) == Result::Accepted,
          "the effect finally applies");
  std::size_t applied = 0;
  for (const auto &r : retry.core().records())
    if (r.key == *commit.key && r.terminal == fusion::Terminal::Applied)
      ++applied;
  require(applied == 1 && retry.pending().empty(), "no duplicate effect on retry");
}

void recovery_hold() {
  using fusion::EditResult;
  using fusion::Result;
  MockBackend backend;
  SemanticController semantic(1, 24, backend, 1);
  KeyRecovery recovery;
  int cleanup_identity = 0;
  CleanupIntent cleanup;
  std::vector<std::string> order;
  auto log = [](const char *, const char *) {};
  auto process = [&](const KeyAction &action) {
    order.push_back(std::string("key:") + static_cast<char>(action.ch));
    const auto decision = semantic.begin_key(action, true);
    if (decision.key)
      semantic.settle_state(*decision.key, EditResult::AppliedReadback);
    return decision.eaten;
  };
  auto write = [&](char32_t character) {
    order.push_back(std::string("write:") + static_cast<char>(character));
  };
  auto reconcile = [&] { cleanup.reconciled(); };
  const auto character = [](char ch) { return KeyAction{KeyAction::Type::AppendChar, ch}; };

  // Uncertain record from a Host disconnect with an issued write.
  const auto preedit = semantic.begin_key(character('p'), true);
  require(semantic.settle_state(*preedit.key, EditResult::AppliedReadback) == Result::Accepted,
          "issued write has a consumed STATE dependency");
  const auto issued = semantic.begin_key({KeyAction::Type::Commit, 0}, true);
  require(issued.key.has_value() && semantic.propose_effect(*issued.key) == Result::Accepted,
          "issued write is proposed");
  const auto ticket = semantic.open_effect(*issued.key);
  require(ticket.has_value(), "write issued before disconnect");
  semantic.core().disconnect();
  const auto rebind_before = semantic.core().rebind();
  const auto probe_before = semantic.pass_probe();
  std::cout << "A5 issued-write: disconnect -> rebind=" << static_cast<int>(rebind_before)
            << " pass_probe=" << static_cast<int>(probe_before) << '\n';
  require(rebind_before == Result::Blocked && probe_before == fusion::Pass::RecoveryRequired,
          "uncertainty blocks rebind before recovery");
  for (char ch : std::string("abc")) {
    require(recovery.on_blocked(semantic, character(ch), KeyRecovery::BlockReason::Uncertain,
                                log, process, write, reconcile) ==
                KeyRecovery::RecoveryOutcome::Held,
            "character held while uncertain");
  }
  require(recovery.held() == 0 && order.size() == 3 && order[0] == "key:a" &&
              order[1] == "key:b" && order[2] == "key:c",
          "third hold forces settlement and writes in order");
  require(semantic.core().rebind() == Result::Accepted &&
              semantic.pass_probe() == fusion::Pass::Clear,
          "recovery bounds the disconnect path");
  const auto next = semantic.begin_key(character('z'), true);
  require(next.eaten && recovery.held() == 0, "the next key is normal");

  // A refused-forever effect is drain-blocked; the same hold path bounds it.
  MockBackend refused_backend;
  SemanticController refused(2, 24, refused_backend, 1);
  KeyRecovery refused_recovery;
  const auto refused_preedit = refused.begin_key(character('p'), true);
  require(refused.settle_state(*refused_preedit.key, EditResult::AppliedReadback) ==
              Result::Accepted,
          "refused effect has a consumed STATE dependency");
  const auto pending = refused.begin_key({KeyAction::Type::Commit, 0}, true);
  require(pending.key.has_value() && refused.propose_effect(*pending.key) == Result::Accepted,
          "refused effect is proposed");
  for (int attempt = 0; attempt < 3; ++attempt) {
    const auto t = refused.open_effect(*pending.key);
    require(t.has_value() &&
                refused.settle_effect(*t, EditResult::RefusedNoMutation) == Result::Accepted,
            "host keeps refusing");
  }
  require(refused.pass_probe() == fusion::Pass::DrainRequired, "drain blocker present");
  std::size_t forced = 0;
  for (char ch : std::string("xyz")) {
    require(refused_recovery.on_blocked(
                refused, character(ch), KeyRecovery::BlockReason::Drain, log,
                [&](const KeyAction &action) {
                  ++forced;
                  const auto d = refused.begin_key(action, true);
                  if (d.key)
                    refused.settle_state(*d.key, EditResult::AppliedReadback);
                  return d.eaten;
                },
                write, reconcile) == KeyRecovery::RecoveryOutcome::Held,
            "drain-blocked character held");
  }
  bool blocking_record_retired = true;
  for (const auto &r : refused.core().records())
    if (r.key == *pending.key)
      blocking_record_retired = false;
  require(forced == 3 && refused.pass_probe() == fusion::Pass::Clear && blocking_record_retired,
          "refused effect settled and held keys written once");
  const auto after_refused = refused.begin_key(character('n'), true);
  require(after_refused.eaten && refused_recovery.held() == 0,
          "next key after drain recovery is normal");

  // Cleanup pending is the third blocking reason.
  MockBackend cleanup_backend;
  SemanticController cleanup_semantic(3, 24, cleanup_backend, 1);
  KeyRecovery cleanup_recovery;
  cleanup.retain(1, &cleanup_identity);
  require(cleanup.request(), "cleanup requested");
  const auto serial = cleanup.serial();
  const auto failed = cleanup.execute(serial, 1, &cleanup_identity, [] { return false; });
  require(failed && !*failed && cleanup.pending(), "cleanup attempted and still pending");
  std::size_t cleanup_writes = 0;
  for (char ch : std::string("qwe")) {
    require(cleanup_recovery.on_blocked(
                cleanup_semantic, character(ch), KeyRecovery::BlockReason::Cleanup, log,
                [&](const KeyAction &action) {
                  ++cleanup_writes;
                  const auto d = cleanup_semantic.begin_key(action, true);
                  if (d.key)
                    cleanup_semantic.settle_state(*d.key, EditResult::AppliedReadback);
                  return d.eaten;
                },
                write, reconcile) == KeyRecovery::RecoveryOutcome::Held,
            "cleanup-blocked character held");
  }
  require(!cleanup.pending() && cleanup_writes == 3, "cleanup fallback and bounded hold complete");
  const auto after_cleanup = cleanup_semantic.begin_key(character('n'), true);
  require(after_cleanup.eaten && cleanup_recovery.held() == 0,
          "next key after cleanup recovery is normal");

  // A non-character key during a hold flushes held keys first, then itself.
  MockBackend mixed_backend;
  SemanticController mixed(4, 24, mixed_backend, 1);
  KeyRecovery mixed_recovery;
  std::vector<std::string> mixed_order;
  auto mixed_process = [&](const KeyAction &action) {
    mixed_order.push_back("key:" + std::to_string(static_cast<int>(action.ch)));
    return true;
  };
  auto mixed_write = [&](char32_t ch) {
    mixed_order.push_back(std::string("write:") + static_cast<char>(ch));
  };
  mixed.core().disconnect();
  require(mixed_recovery.on_blocked(mixed, character('a'), KeyRecovery::BlockReason::Uncertain,
                                    log, mixed_process, mixed_write, reconcile) ==
              KeyRecovery::RecoveryOutcome::Held,
          "first character held");
  const KeyAction escape{KeyAction::Type::Reject, '\0'};
  require(mixed_recovery.on_blocked(mixed, escape, KeyRecovery::BlockReason::Uncertain, log,
                                    mixed_process, mixed_write, reconcile) ==
              KeyRecovery::RecoveryOutcome::Recovered,
          "non-character is never held");
  mixed_process(escape); // caller handles its own current key after recovery
  require(mixed_order == std::vector<std::string>{"key:97", "key:0"},
          "held write precedes the non-character");

  // A forwarded held character is written by the TIP exactly once.
  MockBackend forward_backend;
  SemanticController forward(5, 24, forward_backend, 1);
  KeyRecovery forward_recovery;
  std::size_t writes = 0;
  auto forwarded_action = KeyAction{KeyAction::Type::Commit, 'g'};
  forwarded_action.character = U'g';
  auto forward_process = [&](const KeyAction &) { return false; };
  auto forward_write = [&](char32_t ch) {
    require(ch == U'g', "the physical character is used");
    ++writes;
  };
  require(forward_recovery.on_blocked(forward, forwarded_action,
                                      KeyRecovery::BlockReason::Drain, log, forward_process,
                                      forward_write, reconcile) ==
              KeyRecovery::RecoveryOutcome::Held,
          "forwarded key held");
  const KeyAction noncharacter{KeyAction::Type::Pass, '\0'};
  require(forward_recovery.on_blocked(forward, noncharacter, KeyRecovery::BlockReason::Drain, log,
                                      forward_process, forward_write, reconcile) ==
              KeyRecovery::RecoveryOutcome::Recovered,
          "a non-character flushes the forwarded key");
  require(writes == 1 && forward_recovery.held() == 0, "forwarded character written once");
}

void termination() {
  MockBackend backend;
  SemanticController semantic(1, 8, backend);
  const auto a = semantic.begin_key({KeyAction::Type::AppendChar, 'a'}, true);
  semantic.settle_state(*a.key, EditResult::AppliedReadback);
  const auto effect = semantic.begin_key({KeyAction::Type::Commit, 0}, true);
  semantic.propose_effect(*effect.key);
  const auto ticket = semantic.open_effect(*effect.key);
  require(ticket.has_value(), "normal effect opened");
  int composition = 0, other = 0, external_calls = 0;
  SelfEnd self{7, &composition}; // exactly the scope surrounding real EndComposition
  auto external = [&] {
    ++external_calls;
    semantic.note_composition_terminated();
  };
  require(self.terminated(7, &composition, external), "self callback recognized");
  require(external_calls == 0 && record(semantic.core(), *effect.key).terminal == Terminal::Pending,
          "self callback cannot cancel active settlement");
  require(semantic.settle_effect(*ticket, EditResult::AppliedReadback) == Result::Accepted,
          "normal effect settlement remains valid");
  require(record(semantic.core(), *effect.key).terminal == Terminal::Applied, "effect applied");
  const auto pending = semantic.begin_key({KeyAction::Type::AppendChar, 'b'}, true);
  semantic.enqueue_state(*pending.key, pending.text);
  self = {}; // service's EndComposition has returned
  require(!self.terminated(7, &composition, external), "genuine external callback remains active");
  require(external_calls == 1 && semantic.raw_buffer().empty() && semantic.pending().empty() &&
              record(semantic.core(), *pending.key).terminal == Terminal::Cancelled,
          "external termination reconciles projection and cancels queued work");
  self = {7, &composition};
  require(!self.terminated(8, &composition, [&] { ++external_calls; }),
          "generation not suppressed");
  require(!self.terminated(7, &other, [&] { ++external_calls; }),
          "different composition not suppressed");
}
} // namespace
int main(int argc, char **argv) {
  if (argc != 2)
    return 2;
  try {
    const std::string name = argv[1];
    if (name == "routing")
      routing();
    else if (name == "cleanup")
      cleanup();
    else if (name == "termination")
      termination();
    else if (name == "recovery_write")
      recovery_write();
    else if (name == "recovery_hold")
      recovery_hold();
    else
      return 2;
    std::cout << "PASS orchestration " << name << '\n';
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
