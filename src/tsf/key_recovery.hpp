#pragma once

// R55: the decisions a TSF key path takes when an earlier record or a projection
// cleanup blocks the current key. This module owns no COM object, no edit session
// and no second queue: it reads the SemanticController ledger and asks the caller,
// through narrow callbacks, for the product work (sessions, cleanup, logging).
//
// It is deliberately separate from orchestration.hpp: that file holds stateless
// policy templates, while this one keeps per-context recovery state. Dependencies
// point downward only — TextService -> key recovery -> SemanticController / Core.

#include "tsf/key_map.hpp"
#include "tsf/semantic.hpp"

#include <cinttypes>
#include <cstddef>
#include <cstdio>
#include <vector>

namespace fusion::tsf {

class KeyRecovery {
public:
  // Why this context would cancel the current key.
  enum class BlockReason { Uncertain, Drain, Cleanup };
  // Held = the current character was taken into the buffer and must not be
  // processed again by the caller. Recovered = blockers were force-settled and
  // held keys were processed; the caller handles its own current key as usual.
  enum class RecoveryOutcome { Held, Recovered };

  // D072 §7.2 drain-before-PASS. Inputs: the live controller and callbacks for
  // the two session forms (frontend work, one prior effect). Output: the caller
  // has issued at most one drain opportunity. Failure: a refused session leaves
  // the work queued; no result is faked. Never throws.
  template <typename Log, typename DrainFrontend, typename DrainEffect>
  void drain_prior_effect(SemanticController &semantic, Log log, DrainFrontend drain_frontend,
                          DrainEffect drain_effect) const {
    if (semantic.real_frontend() && !semantic.pending().empty()) {
      drain_frontend();
      return;
    }
    const fusion::Pass probe = semantic.pass_probe();
    if (probe == fusion::Pass::Clear)
      return;
    if (probe == fusion::Pass::DrainRequired) {
      const auto work = semantic.drain_work();
      if (work && work->kind == fusion::Kind::Effect)
        drain_effect(*work);
      return;
    }
    char details[64];
    std::snprintf(details, sizeof(details), "probe=%d", static_cast<int>(probe));
    log("PASS_FENCE", details);
  }

  // Decide the settle-or-cancel half of a PASS key. Inputs: the current decision
  // and a callback that performs projection cleanup and answers whether the
  // intent is still pending. Output: true = the current key was eaten by an
  // explicit cancellation; false = genuine PASS. Failure: capacity exhaustion
  // is logged and never reported as PASS. Never throws.
  template <typename Log, typename DrainFrontend, typename DrainEffect, typename RejectCleanup,
            typename ProcessKey, typename WriteCharacter, typename ReconcileCleanup>
  bool handle_pass_key(SemanticController &semantic, const SemanticDecision &decision,
                       const KeyAction *action, BlockReason reason, Log log,
                       DrainFrontend drain_frontend, DrainEffect drain_effect,
                       RejectCleanup reject_cleanup, ProcessKey process, WriteCharacter write,
                       ReconcileCleanup reconcile_cleanup) {
    drain_prior_effect(semantic, log, drain_frontend, drain_effect);
    if (semantic.finish_pass() && !reject_cleanup()) {
      char details[256];
      std::snprintf(details, sizeof(details), "genuine symbolic=%s", decision.symbolic.c_str());
      log("PASS", details);
      return false;
    }
    if (action != nullptr &&
        on_blocked(semantic, *action, reason, log, process, write, reconcile_cleanup) ==
            RecoveryOutcome::Held)
      return true;
    if (semantic.finish_pass() && !reject_cleanup()) {
      char details[256];
      std::snprintf(details, sizeof(details), "genuine symbolic=%s", decision.symbolic.c_str());
      log("PASS", details);
      return false;
    }
    return cancel_current_key(semantic, log);
  }

  // Explicit §7.3 disposition for a key that cannot lawfully pass. Input: the
  // live controller. Output: true = eaten, with one CANCELLED_RECOVERY terminal
  // when admission allowed it. Failure: capacity exhaustion is logged, never
  // reported as PASS. Never throws.
  template <typename Log>
  bool cancel_current_key(SemanticController &semantic, Log log) const {
    const fusion::Key cancelled = semantic.cancel_pass_recovery();
    if (cancelled.sequence != 0) {
      char details[64];
      std::snprintf(details, sizeof(details), "key.seq=%" PRIu64, cancelled.sequence);
      log("CANCELLED_RECOVERY", details);
      return true;
    }
    log("PASS_FENCE_CAPACITY", "recovery-reserve-invariant-broken");
    return true;
  }

  // R55 bounded hold. Inputs: the live controller, the current physical action,
  // the blocking reason, and callbacks for logging, re-dispatch, writing a
  // forwarded character and reconciling a projection cleanup. Output: the
  // disposition above. Failure: at most three characters are ever held; a
  // non-character key is never held and always triggers recovery. Never throws.
  template <typename Log, typename ProcessKey, typename WriteCharacter, typename ReconcileCleanup>
  RecoveryOutcome on_blocked(SemanticController &semantic, const KeyAction &action,
                             BlockReason reason, Log log, ProcessKey process,
                             WriteCharacter write, ReconcileCleanup reconcile_cleanup) {
    const bool character = action.type == KeyAction::Type::AppendChar ||
                           action.type == KeyAction::Type::Commit;
    if (!character) {
      force_settle(semantic, log, "noncharacter", reconcile_cleanup);
      replay_held(process, write);
      return RecoveryOutcome::Recovered;
    }
    held_.push_back(action);
    char hold[160];
    std::snprintf(hold, sizeof(hold),
                  "cid=%" PRIu64 " held=%zu reason=%s", semantic.context_id(), held_.size(),
                  reason_name(reason));
    log("RECOVERY_HOLD", hold);
    if (held_.size() >= kRecoveryHoldLimit) {
      force_settle(semantic, log, "limit", reconcile_cleanup);
      replay_held(process, write);
    }
    return RecoveryOutcome::Held;
  }

  std::size_t held() const { return held_.size(); }

  // Force-settle every blocking record and restore admission. Inputs: the live
  // controller, log sink, trigger name and the cleanup reconciliation callback.
  // Output: the number of ledger records settled. SemanticController/Core own
  // every transition: uncertain records use Core::reconcile/reconcile_state,
  // refused or queued records use Core::reject, and pending work is dropped only
  // after each entry has an explicit terminal. Never throws.
  template <typename Log, typename ReconcileCleanup>
  std::size_t force_settle(SemanticController &semantic, Log log, const char *trigger,
                           ReconcileCleanup reconcile_cleanup) {
    auto &core = semantic.core();
    std::size_t settled = 0;
    std::vector<fusion::Key> uncertain;
    for (const auto &record : core.records())
      if (record.uncertain && record.key.binding == core.binding())
        uncertain.push_back(record.key);
    for (const auto &key : uncertain) {
      fusion::Result result = fusion::Result::Invalid;
      for (const auto &record : core.records()) {
        if (record.key != key)
          continue;
        result = record.kind == fusion::Kind::Effect && record.ticket
                     ? core.reconcile(*record.ticket, fusion::Readback::NoEffect)
                     : core.reconcile_state(key, fusion::Readback::NoEffect);
        break;
      }
      if (result == fusion::Result::Accepted)
        ++settled;
    }
    // Every record still Pending is a blocker the host keeps refusing, or work
    // that never reached an edit session. Core::reject gives each an explicit
    // FailedNoEffect terminal; a refused effect has already released its ticket,
    // so reject is applicable. Walking Core rather than only the fallback queue
    // is what bounds a refused-forever effect: probe_pass() and prior_pending()
    // both read Core's records, not the queue.
    std::vector<fusion::Key> pending_keys;
    for (const auto &record : core.records())
      if (record.terminal == fusion::Terminal::Pending && !record.uncertain &&
          record.key.binding == core.binding())
        pending_keys.push_back(record.key);
    for (const auto &key : pending_keys)
      if (core.reject(key) == fusion::Result::Accepted)
        ++settled;
    semantic.clear_pending();
    reconcile_cleanup(); // CleanupIntent's existing bounded fallback
    semantic.retire_terminals();
    (void)core.rebind(); // uncertainty is gone; admission may resume
    char details[160];
    std::snprintf(details, sizeof(details),
                  "cid=%" PRIu64 " held=%zu settled=%zu trigger=%s", semantic.context_id(),
                  held_.size(), settled, trigger);
    log("RECOVERY_FORCED", details);
    return settled;
  }

private:
  static const char *reason_name(BlockReason reason) {
    switch (reason) {
    case BlockReason::Uncertain:
      return "uncertain";
    case BlockReason::Drain:
      return "drain";
    case BlockReason::Cleanup:
      return "cleanup";
    }
    return "?";
  }
  template <typename ProcessKey, typename WriteCharacter>
  void replay_held(ProcessKey process, WriteCharacter write) {
    for (const auto &action : held_) {
      // The existing key path answers eaten=false for a genuine engine forward.
      // That character was eaten while held, so the TIP writes it itself, in
      // order, using the character the physical key already computed.
      if (!process(action)) {
        const auto character = action.character != 0
                                   ? action.character
                                   : static_cast<char32_t>(static_cast<unsigned char>(action.ch));
        if (character != 0)
          write(character);
      }
    }
    held_.clear();
  }
  // A stuck context must not eat an unbounded burst. Three keys cover the short
  // burst measured in the owner report while keeping the keyless window small.
  static constexpr std::size_t kRecoveryHoldLimit = 3;
  std::vector<KeyAction> held_;
};

} // namespace fusion::tsf
