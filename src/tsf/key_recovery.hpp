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
  enum class Route { Proceed, QueueBehind, EatWaiting };

  // Returns the printable character already classified for this physical key,
  // or zero when there is no character. The Mock path supplies a raw character.
  static char32_t character(const KeyAction &action) {
    if (action.character >= 0x20 && action.character != 0x7f)
      return action.character;
    if (action.type == KeyAction::Type::AppendChar)
      return static_cast<unsigned char>(action.ch);
    return action.type == KeyAction::Type::Commit ? U' ' : 0;
  }

  // Reports whether the live ledger or projection has unresolved work.
  // Empty ledger, queue and cleanup mean the key can proceed. Never mutates.
  static bool blocked(const SemanticController &semantic, bool cleanup_pending) {
    return cleanup_pending || !semantic.pending().empty() || semantic.pass_probe() != Pass::Clear;
  }

  // Reconciles fenced accounting, then routes this key. A character joins the
  // FIFO. A non-character gets one sync drain; remaining work eats that key.
  // If reconciliation cannot restore readiness, Core still blocks admission.
  template <typename Log, typename CleanupPending, typename Drain>
  Route before_key(SemanticController &semantic, const KeyAction &action, Log log,
                   CleanupPending cleanup_pending, Drain drain) {
    settle_uncertain(semantic, log);
    if (!blocked(semantic, cleanup_pending()))
      return Route::Proceed;
    ++counts_.waits;
    if (character(action) != 0) {
      ++counts_.queued_behind;
      return Route::QueueBehind;
    }
    drain();
    settle_uncertain(semantic, log);
    if (!blocked(semantic, cleanup_pending()))
      return Route::Proceed;
    eat_waiting(semantic, log);
    return Route::EatWaiting;
  }

  // Records an eaten key while work remains waiting, including when a reentrant
  // callback cannot drain it. Failure to allocate a terminal is logged.
  template <typename Log>
  void eat_waiting(SemanticController &semantic, Log log) {
    ++counts_.eaten_waiting;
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

  // Returns the current context counters by value. Never fails.
  RecoveryCounts counts() const { return counts_; }

private:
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
