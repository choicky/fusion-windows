#include "mock.hpp"
#include "tsf/key_recovery.hpp"
#include "tsf/observation.hpp"
#include "tsf/orchestration.hpp"
#include "tsf/semantic.hpp"
#ifdef FUSION_TSF_COM_FIXTURE
#include "tsf/candidate_view.hpp"
#endif
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#ifdef FUSION_TSF_COM_FIXTURE
namespace fusion::test {
bool run_tsf_edit_case(std::string_view name);
}
#endif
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
// R55 A4: the write rule is a pure decision. They are
// driven with the existing MockBackend/SemanticController fixture: no COM, no
// edit session and no live Host are needed to prove the ledger behaviour.
void recovery_write() {
  using fusion::EditResult;
  using fusion::Result;
  // A successful write with a changed readback is applied, not uncertain.
  require(fusion::tsf::observed_edit(true) == EditResult::AppliedReadback,
          "host readback change is not a write failure");
  require(fusion::tsf::observed_edit(false) == EditResult::RefusedNoMutation,
          "a failed write stays retryable");
  MockBackend backend;
  SemanticController semantic(1, 16, backend, 1);
  const auto first = semantic.begin_key({KeyAction::Type::AppendChar, 'a'}, true);
  require(semantic.settle_state(*first.key, fusion::tsf::observed_edit(true)) ==
              Result::Accepted,
          "mismatched STATE settles");
  require(record(semantic.core(), *first.key).terminal == fusion::Terminal::Consumed &&
              semantic.pass_probe() == fusion::Pass::Clear,
          "a mismatch leaves the next key unblocked");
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

void recovery_queue() {
  using namespace fusion;
  MockBackend backend;
  SemanticController semantic(1, 32, backend, 2);
  KeyRecovery recovery;
  CleanupIntent cleanup;
  int composition = 0;
  std::vector<std::string> lines;
  auto log = [&](const char *event, const char *fields) {
    lines.push_back(std::string(event) + " " + fields);
  };
  auto work = [&](Kind kind, const char *text, std::uint64_t required = 0) {
    const auto key = semantic.core().own(kind, true);
    require(key.has_value(), "fixture admitted work");
    if (kind == Kind::Effect) {
      require(semantic.core().propose_effect(*key, required) == Result::Accepted, "effect proposed");
      semantic.enqueue_effect(*key, text);
    } else {
      semantic.enqueue_state(*key, text);
    }
    return *key;
  };
  unsigned drains = 0;
  auto route = [&](const KeyAction &key, bool allows = true) {
    recovery.settle_uncertain(semantic, log);
    recovery.note_dispatch(semantic, cleanup.pending());
    return recovery.route_forwarded(semantic, key, allows, false, log,
                                    [&] { return cleanup.pending(); },
                                    [&] { ++drains; }, [](bool) {});
  };
  const KeyAction letter{KeyAction::Type::AppendChar, 'x'};
  const KeyAction command{KeyAction::Type::Pass};
  const auto state = work(Kind::State, "preedit");
  require(!KeyRecovery::blocks_pass(semantic, false) &&
              route(command) == KeyRecovery::Forwarded::Pass && drains == 0,
          "a forwarded command passes a state-only queue");
  const auto commit = work(Kind::Effect, "first", state.sequence);
  require(!semantic.open_effect(commit), "an admitted async state still blocks its commit");
  require(route(letter) == KeyRecovery::Forwarded::WriteCharacter && drains == 0,
          "characters queue immediately behind a waiting state");
  const auto forwarded_ch = KeyRecovery::character(letter);
  require(forwarded_ch == U'x', "reuse the physical character for a forwarded key");
  const auto forwarded = work(Kind::Effect, "x");
  require(route(command) == KeyRecovery::Forwarded::Eat && drains == 1,
          "non-character tries one drain then is eaten");
  const auto record_count = semantic.core().records().size();
  require(route(letter, false) == KeyRecovery::Forwarded::Eat && drains == 2 &&
              semantic.core().records().size() == record_count,
          "denied character cannot write or create a cancellation record");
  require(lines.back() == "CANCELLED_RECOVERY cid=1 reason=waiting",
          "policy-denied key logs without an ownership sequence");
  require(lines.back().find("reason=waiting") != std::string::npos, "waiting disposition logged");
  require(semantic.pending().size() == 3 &&
              record(semantic.core(), state).terminal == Terminal::Pending,
          "waiting work survives both key paths");
  require(semantic.settle_front_state(state, observed_edit(false)) == Result::Accepted,
          "failed state write has a known outcome");
  recovery.write_failed(semantic, state, Kind::State, log);
  require(record(semantic.core(), state).terminal == Terminal::FailedNoEffect,
          "failed state write settled without mutation");
  require(lines.back() == "RECOVERY_LOST cid=1 count=1 reason=write-failed",
          "failed state accounted for");
  std::string written;
  auto apply = [&](Key key) {
    require(semantic.pending().front().key == key, "writes follow queue order");
    const auto ticket = semantic.open_effect(key);
    require(ticket.has_value(), "queued effect opens");
    written += semantic.pending().front().text;
    require(semantic.settle_effect(*ticket, observed_edit(true)) == Result::Accepted &&
                !semantic.open_effect(key),
            "effect applies exactly once");
  };
  apply(commit);
  cleanup.retain(1, &composition);
  require(cleanup.request(), "cleanup has an admitted opportunity");
  require(route(letter) == KeyRecovery::Forwarded::WriteCharacter, "key can queue behind cleanup");
  const auto next = work(Kind::Effect, "next");
  require(written == "first" && cleanup.pending(), "queue leaves committed text alone");
  require(cleanup.execute(cleanup.serial(), 1, &composition, [] { return true; }) == true,
          "composition actually ended");
  apply(forwarded);
  apply(next);
  require(written == "firstxnext" && semantic.pending().empty(), "document order preserved");
  require(route(command) == KeyRecovery::Forwarded::Pass && drains == 2,
          "a clear context passes a non-character");

  const auto first_denied = work(Kind::Effect, "denied");
  const auto untouched = work(Kind::Effect, "still waiting");
  recovery.no_session(semantic, first_denied.sequence, log);
  require(record(semantic.core(), first_denied).terminal == Terminal::FailedNoEffect &&
              semantic.pending().size() == 1 && semantic.pending().front().key == untouched,
          "only the prefix covered by both refused requests may be dropped");
  require(lines.back() == "RECOVERY_LOST cid=1 count=1 reason=no-session", "no session logged");
  apply(untouched);

  unsigned dispatches = 0;
  for (int i = 0; i < 5; ++i) {
    ++dispatches;
    const auto denied = work(Kind::Effect, "refused");
    const auto ticket = semantic.open_effect(denied);
    require(ticket.has_value(), "refusal fixture opened effect");
    require(semantic.settle_effect(*ticket, observed_edit(false)) == Result::Accepted,
            "Core released the refused write ticket");
    recovery.write_failed(semantic, denied, Kind::Effect, log);
    require(record(semantic.core(), denied).terminal == Terminal::FailedNoEffect &&
                semantic.pending().empty(),
            "failed effect retires without redispatch");
  }
  require(dispatches == 5, "each key dispatched once");

  const auto issued = work(Kind::Effect, "fenced");
  require(semantic.open_effect(issued).has_value(), "issued effect can become uncertain");
  semantic.core().disconnect();
  require(semantic.pass_probe() == Pass::RecoveryRequired, "fence produced uncertainty");
  require(route(letter) == KeyRecovery::Forwarded::Pass && semantic.finish_pass(),
          "next key proceeds immediately after accounting");
  const auto handled = semantic.begin_key(letter, true);
  require(handled.eaten && handled.key.has_value(), "current key handled normally");
  semantic.enqueue_state(*handled.key, handled.text);
  require(lines.back() == "RECOVERY_SETTLED cid=1 settled=1", "fence settlement logged");
  recovery.teardown(semantic.context_id(), semantic.pending().size(), log);
  require(lines.back() == "RECOVERY_LOST cid=1 count=1 reason=teardown",
          "undeliverable queued work counted at teardown");
  const auto summary = summarize_teardown(semantic.core().records(), semantic.pending().size(),
                                          recovery.counts());
  require(summary.queued == 1 && summary.recovery.waits == 5 &&
              summary.recovery.queued_behind == 2 && summary.recovery.eaten_waiting == 2 &&
              summary.recovery.lost == 8 && summary.recovery.settled == 1,
          "teardown recovery counts");
}

// The MockBackend constructor has no Host reset obligation. This transport-free
// backend exercises the real-frontend reset intent without launching a Host.
class ResetBackend final : public Backend {
public:
  bool bind(Binding) override { return true; }
  bool reset(Binding) override {
    ++resets;
    return true;
  }
  void unbind(Binding) override {}
  bool healthy() const override { return true; }
  std::uint64_t session_id() const override { return 1; }
  BackendBatch send(const BackendStimulus &) override { return {}; }

  unsigned resets = 0;
};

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

  ResetBackend host;
  SemanticController real(2, 8, host);
  const auto queued = real.core().own(Kind::Effect, true);
  require(queued && real.core().propose_effect(*queued, 0) == Result::Accepted,
          "real-frontend effect is queued");
  real.enqueue_effect(*queued, "stale");
  const auto count = real.pending().size();
  real.note_composition_terminated();
  KeyRecovery recovery;
  std::vector<std::string> lines;
  auto log = [&](const char *event, const char *details) {
    lines.push_back(std::string(event) + " " + details);
  };
  recovery.composition_terminated(real.context_id(), count, log);
  recovery.teardown(real.context_id(), real.pending().size(), log);
  const auto summary = summarize_teardown(real.core().records(), real.pending().size(),
                                          recovery.counts());
  require(record(real.core(), *queued).terminal == Terminal::Cancelled && summary.queued == 0 &&
              summary.recovery.lost == 1 &&
              lines == std::vector<std::string>{"RECOVERY_LOST cid=2 count=1 reason=terminated"},
          "termination loss is counted exactly once in teardown");
  require(real.backend_reset_pending() && host.resets == 0, "reset armed inside the callback");
  const auto reset = real.flush_backend_reset(ResetSource::Terminated);
  require(reset.issued && reset.ok && host.resets == 1 && !real.backend_reset_pending(),
          "one Host reset runs outside the callback");
}
} // namespace
int main(int argc, char **argv) {
  if (argc != 2)
    return 2;
#ifdef FUSION_TSF_COM_FIXTURE
  // D1: tests never query the installed tray; the product default stays the real check.
  fusion::tsf::CandidateView::set_default_tray_bridge(fusion::tsf::CandidateView::no_tray_bridge());
#endif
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
    else if (name == "recovery_queue")
      recovery_queue();
#ifdef FUSION_TSF_COM_FIXTURE
    else if (fusion::test::run_tsf_edit_case(name)) {
      // The Windows fixture exercises the production TextService.
    }
#endif
    else
      return 2;
#ifdef FUSION_TSF_COM_FIXTURE
    if (fusion::tsf::CandidateView::production_tray_lookup_count() != 0) {
      std::cerr << "tsf_orchestration: test reached the production tray lookup\n";
      return 1;
    }
#endif
    std::cout << "PASS orchestration " << name << '\n';
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
