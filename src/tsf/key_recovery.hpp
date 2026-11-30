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
  template <typename Log, typename DrainFrontend, typename DrainEffect, typename RejectCleanup>
  bool handle_pass_key(SemanticController &semantic, const SemanticDecision &decision, Log log,
                       DrainFrontend drain_frontend, DrainEffect drain_effect,
                       RejectCleanup reject_cleanup) const {
    drain_prior_effect(semantic, log, drain_frontend, drain_effect);
    if (semantic.finish_pass()) {
      if (reject_cleanup())
        return cancel_current_key(semantic, log);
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

private:
  // Per-context recovery state is added in the behaviour commit; the move-only
  // commit keeps no buffer so the existing cancellation behaviour is unchanged.
};

} // namespace fusion::tsf
