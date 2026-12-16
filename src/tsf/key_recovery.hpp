#pragma once

#include "tsf/key_map.hpp"
#include "tsf/lifecycle.hpp"
#include "tsf/semantic.hpp"

#include <cinttypes>
#include <cstddef>
#include <cstdio>

namespace fusion::tsf {

// Owns per-context recovery decisions and counts. TextService supplies edit
// session evidence; SemanticController and Core retain the one work queue.
class KeyRecovery {
public:
  enum class Forwarded { Pass, WriteCharacter, Eat };

  // Returns the printable character already classified for this physical key,
  // or zero when there is no character. The Mock path supplies a raw character.
  static char32_t character(const KeyAction &action) {
    if (action.character >= 0x20 && action.character != 0x7f)
      return action.character;
    if (action.type == KeyAction::Type::AppendChar)
      return static_cast<unsigned char>(action.ch);
    return action.type == KeyAction::Type::Commit ? U' ' : 0;
  }

  // Reports whether earlier effects or cleanup prevent native PASS. Queued
  // state alone never blocks. This query has no side effects.
  static bool blocks_pass(const SemanticController &semantic, bool cleanup_pending) {
    return cleanup_pending || semantic.pass_probe() != Pass::Clear;
  }

  // The only pass that may clear a live composition: the engine gave no decision for
  // this key. That is a FailOpen on the real frontend (the Host was unreachable, a
  // reconnect or rebind failed, the hard policy refused it, or it was never dispatched),
  // a transport-generated Forward (no write), or a genuine Mock PASS. A
  // key the engine received and then forwarded keeps both this composition and the
  // engine's own buffer: Fcitx decides what a lone Shift press means and settles it on
  // release (`Hotkey/AltTriggerKeys`), and `SwitchInputMethodBehavior` decides what that
  // commit is. Clearing on a forwarded key is what erased the composing `a` from
  // `Shift_R+a` when another Shift was pressed (R56).
  static bool engine_gave_no_decision(const SemanticDecision &decision) {
    return !decision.forward || decision.transport_generated;
  }

  // Notes a dispatch against an entry with work already pending. Returns whether it
  // waited behind work. A clear entry leaves counts alone.
  bool note_dispatch(const SemanticController &semantic, bool cleanup_pending) {
    const bool waiting = blocks_pass(semantic, cleanup_pending) || !semantic.pending().empty();
    counts_.waits += waiting;
    return waiting;
  }

  // Counts an engine-owned key with queued document results behind existing work.
  // Zero operations or a previously clear entry do not add a count.
  void note_owned(bool was_waiting, std::size_t operations) {
    if (was_waiting && operations != 0)
      ++counts_.queued_behind;
  }

  // Routes a forwarded or fail-open key after engine dispatch. `may_clear_composition`
  // is `engine_gave_no_decision(decision)` for this key: only that pass may request
  // cleanup of a live composition. An engine-forwarded key passes with the composition
  // and the engine's buffer untouched. The caller supplies policy, cleanup status, a
  // single drain and a cleanup callback. Denied keys never get a write or a
  // cancellation record. Failed drains preserve the barrier.
  template <typename Log, typename CleanupPending, typename Drain, typename Cleanup>
  Forwarded route_forwarded(SemanticController &semantic, const KeyAction &action, bool allows,
                            bool may_clear_composition, Log log, CleanupPending cleanup_pending,
                            Drain drain, Cleanup cleanup) {
    if (allows && character(action) != 0 &&
        (blocks_pass(semantic, cleanup_pending()) || !semantic.pending().empty())) {
      ++counts_.queued_behind;
      return Forwarded::WriteCharacter;
    }
    const bool needs_drain = blocks_pass(semantic, cleanup_pending());
    if (needs_drain) {
      drain();
      settle_uncertain(semantic, log);
      if (blocks_pass(semantic, cleanup_pending())) {
        eat_waiting(semantic, log, allows);
        return Forwarded::Eat;
      }
    }
    if (allows) {
      // A replaceable state queue does not claim this key. Request cleanup
      // without a sync drain and leave the admitted work with the pump. Only a pass
      // the engine never decided may clear a live composition (see
      // `engine_gave_no_decision`); an engine-forwarded key leaves it to Fcitx.
      const bool state_only = !semantic.pending().empty();
      if (may_clear_composition)
        cleanup(!needs_drain && !state_only);
      if (!state_only && blocks_pass(semantic, cleanup_pending())) {
        if (character(action) != 0) {
          ++counts_.queued_behind;
          return Forwarded::WriteCharacter;
        }
        eat_waiting(semantic, log, true);
        return Forwarded::Eat;
      }
    }
    return Forwarded::Pass;
  }

  // Records an eaten key while work remains waiting, including when a reentrant
  // callback cannot drain it. Failure to allocate a terminal is logged.
  template <typename Log>
  void eat_waiting(SemanticController &semantic, Log log, bool record_key) {
    ++counts_.eaten_waiting;
    if (!record_key) {
      char details[80];
      std::snprintf(details, sizeof(details), "cid=%" PRIu64 " reason=waiting",
                    semantic.context_id());
      log("CANCELLED_RECOVERY", details);
      return;
    }
    const Key cancelled = semantic.cancel_pass_recovery();
    if (cancelled.sequence == 0) {
      log("PASS_FENCE_CAPACITY", "recovery-reserve-invariant-broken");
      return;
    }
    char details[96];
    std::snprintf(details, sizeof(details), "cid=%" PRIu64 " key.seq=%" PRIu64 " reason=waiting",
                  semantic.context_id(), cancelled.sequence);
    log("CANCELLED_RECOVERY", details);
  }

  // Waiting work still has an execution opportunity and is never rejected;
  // refused work last failed its write or was denied both edit-session forms.
  // Core observes the write outcome; the TIP observes session admission.

  // Records a write failure after the Core transition for this key succeeded.
  // Core already settles STATE refusals; for an EFFECT, reject its released
  // ticket's key. A failed ledger transition leaves its work queued.
  template <typename Log>
  void write_failed(SemanticController &semantic, Key key, Kind kind, Log log) {
    if (kind == Kind::Effect && semantic.core().reject(key) != Result::Accepted)
      return;
    semantic.discard_settled_work();
    record_loss(semantic.context_id(), 1, "write-failed", log);
  }

  // Called only for the queue prefix covered by both refused requests.
  // Rejects that prefix through Core and records successful rejections.
  // Any unresolved, issued or newer work stays queued.
  template <typename Log>
  void no_session(SemanticController &semantic, std::uint64_t through, Log log) {
    std::size_t lost = 0;
    for (const auto &work : semantic.pending()) {
      if (work.key.sequence <= through &&
          semantic.reject_unadmitted(work.key) == Result::Accepted)
        ++lost;
    }
    if (lost != 0) {
      semantic.discard_settled_work();
      record_loss(semantic.context_id(), lost, "no-session", log);
    }
  }

  // Adds the count of work the dying context can no longer write. Zero is a
  // no-op. The caller still owns the context fence and destruction.
  template <typename Log>
  void teardown(std::uint64_t cid, std::size_t unpublished, Log log) {
    if (unpublished != 0)
      record_loss(cid, unpublished, "teardown", log);
  }

  // Records the already-cancelled FIFO count for an external termination in cid.
  // A zero count emits nothing. The caller owns cancellation and reset.
  template <typename Log>
  void composition_terminated(std::uint64_t cid, std::size_t cancelled, Log log) {
    if (cancelled != 0)
      record_loss(cid, cancelled, "terminated", log);
  }

  // Returns the current context counters by value. Never fails.
  RecoveryCounts counts() const { return counts_; }

  // Accounts for uncertainty in the current binding and attempts to rebind it.
  // It writes no document text. An unresolved binding remains fenced in Core.
  template <typename Log>
  void settle_uncertain(SemanticController &semantic, Log log) {
    if (semantic.pass_probe() != Pass::RecoveryRequired)
      return;
    auto &core = semantic.core();
    std::size_t settled = 0;
    for (const auto &record : core.records()) {
      if (!record.uncertain || record.key.binding != core.binding())
        continue;
      const Result result = record.kind == Kind::Effect && record.ticket
                                ? core.reconcile(*record.ticket, Readback::NoEffect)
                                : core.reconcile_state(record.key, Readback::NoEffect);
      if (result == Result::Accepted)
        ++settled;
    }
    semantic.discard_settled_work();
    semantic.retire_terminals();
    (void)core.rebind();
    counts_.settled += settled;
    char details[80];
    std::snprintf(details, sizeof(details), "cid=%" PRIu64 " settled=%zu",
                  semantic.context_id(), settled);
    log("RECOVERY_SETTLED", details);
  }

private:
  template <typename Log>
  void record_loss(std::uint64_t cid, std::size_t count, const char *reason, Log log) {
    counts_.lost += count;
    char details[112];
    std::snprintf(details, sizeof(details), "cid=%" PRIu64 " count=%zu reason=%s", cid, count,
                  reason);
    log("RECOVERY_LOST", details);
  }

  RecoveryCounts counts_;
};

} // namespace fusion::tsf
