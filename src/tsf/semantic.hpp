#pragma once

// Stage 2.5 TSF<->Host adapter for one logical TSF context.
//
// This class is deliberately free of TSF/Win32 types so its routing, ownership
// admission, fallback queue and settlement bookkeeping are deterministically
// testable. It owns NO second ledger and NO semantic engine: every causal
// transition delegates to the existing fusion::Core through fusion::Host, and
// semantic verdicts come from the selected Mock or Fcitx Backend. The TSF
// shell supplies: the Windows hard-policy answer (policy_allows), real edit
// observations (fusion::EditResult), and projection notifications.
//
// Settlement follows D072 A': effect tickets are opened only after an edit
// session is granted and revalidated, immediately before the real mutation
// (see open_effect). Sync refusal never fakes success: the owned key stays in
// the fallback queue (enqueue_*) until a later session settles it, and a PASS
// key cannot overtake unresolved work (finish_pass).

#include "fusion/backend.hpp"
#include <functional>
#include "fusion/core.hpp"
#include "fusion/host.hpp"
#include "mock_backend.hpp"
#include "tsf/deferred_reset.hpp"
#include "tsf/key_map.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace fusion::tsf {

struct FrontendWork {
  BackendOperation operation;
  Key key;
};

struct SemanticDecision {
  enum class Route {
    Pass,              // backend says genuine PASS; caller must run finish_pass
    State,             // owned STATE key; text is the full preedit projection
    Effect,            // owned EFFECT key; text is the immutable commit intent
    Reject,            // owned key failed after ownership; already settled here
    FailOpen,          // ownership was NOT admitted (policy/capacity): not eaten
    CancelledRecovery, // ownership admitted, then explicitly cancelled (§7.3)
  };
  Route route = Route::Pass;
  bool eaten = false;   // TSF pfEaten answer for the physical key
  std::string symbolic; // input handed to the Mock Backend (oracle trace)
  std::uint64_t backend_session_id = 0;
  std::uint64_t stimulus_id = 0;
  std::size_t operation_count = 0;
  Intent intent = Intent::Pass;
  std::string text; // STATE/EFFECT text to materialize, when routed
  std::optional<Key> key;
  std::vector<FrontendWork> frontend; // callback order, never folded
  bool forward = false;
  bool transport_generated = false;
  // Candidate page projection carried by this dispatch, present whenever the
  // Backend batch contained a CandidateSnapshot. An empty page is the authoritative
  // hide signal, not "no change". Never a second copy of engine candidate state.
  std::optional<CandidatePage> page;
};

// A candidate UI operation. It is a non-key semantic action: the caller asks the
// engine to select a page-local candidate or turn the page. Selection must never
// be simulated as a numeric key (D072 §7.4, D082).
enum class CandidateAction { Select, PageNext, PagePrev };

// Identity of the dispatch that produced the currently displayed candidate page.
// A candidate action is admitted only while this fence still matches the live
// backend session, context binding and link incarnation/connection; a move drops
// the projection so a stale page never materializes against a new context.
struct PageFence {
  std::uint64_t backend_session_id = 0;
  Binding binding{};
  std::uint64_t stimulus_id = 0;
  std::uint64_t host_incarnation = 0;
  std::uint64_t connection_generation = 0;
};

// One queued execution opportunity after a refused synchronous session.
struct PendingWork {
  Kind kind = Kind::State;
  Key key{};
  std::string text; // Real frontend: immutable callback; Mock STATE: latest-wins
  // Real frontend SetPreedit only: the displayed preedit's segments/format and
  // engine cursor (fcitx::Text contract). Absent = plain text, caret at end.
  std::optional<FormattedPreedit> preedit;
  std::optional<std::uint32_t> commit_cursor;
  std::string pass_over;
  bool motion = false; // Preserve entry mode across recovery and reconnect.
  // Once armed, even an interrupted same-key quote is a closing commit.
  bool closing_only = false;
  std::optional<Key> satisfied_reset;
};

// What a call to `flush_backend_reset` actually did. `issued` is the only honest answer to
// "did this boundary reset the Host context": a second arrival for an intent someone else
// already ran issues nothing. `ok` is the Host's own answer, reported, never acted on here.
struct ResetFlush {
  bool issued = false;
  bool ok = false;
};

class SemanticController {
public:
  SemanticController(std::uint64_t context_id, std::size_t capacity,
                     fusion::test::MockBackend &backend, std::size_t recovery_reserve = 0);

  SemanticController(std::uint64_t context_id, std::size_t capacity, Backend &backend,
                     std::size_t recovery_reserve = 0);
  bool real_frontend() const { return real_backend_ != nullptr; }
  // T routing eligibility; real Fcitx consumption is determined only by send().
  bool routes_key(const KeyAction &action) const;
  void application_handled(const KeyAction &action);
  void document_changed() { preceding_ = ApplicationInput::Other; }
  void blocked_input(bool keyboard_closed = false) {
    preceding_ = keyboard_closed ? ApplicationInput::Other : ApplicationInput::None;
  }

  // Key-callback entry point: classification -> hard policy -> ownership
  // admission -> Mock Backend response -> routing. See SemanticDecision.
  SemanticDecision begin_key(const KeyAction &action, bool policy_allows,
                             const std::function<bool()> &clear_stale = {});

  // Key-up entry point for a modifier-only key whose down this shell relayed. It owns no
  // composition and materializes nothing: it asks the engine whether the press completed
  // one of its own modifier-only bindings, and reports what the engine decided. Only the
  // Shift keys are relayed (see routes_release); every other release is not ours.
  SemanticDecision release_key(const KeyAction &action);

  // How many complete candidate rows the popup can draw with the current work area, display
  // DPI and font. Sent with every stimulus: it is the only part of "where the scroll page
  // ends" that this side knows, and the Host needs it to group rows the same way the popup
  // draws them. 0 keeps the Host maximum.
  void set_window_rows(int rows) { window_rows_ = rows < 0 ? 0 : (rows > 5 ? 5 : rows); }
  int window_rows() const { return window_rows_; }

  // Whether a key-up of this key may be relayed at all: a Shift key whose press this
  // shell relayed and that stayed lone, nothing else.
  bool routes_release(const KeyAction &action) const;

  // Whether a release may be relayed *and* has the resources to be settled: `routes_release`
  // plus the ledger admission the release's own document work needs. This is the one answer
  // both the T and the K callback use, so T can never claim a release that K would refuse
  // (a claimed key-up the application never sees is a stuck modifier on its side).
  bool release_admissible(const KeyAction &action) const;

  // Records whether a key-down starts the press a modifier-only release may settle.
  // Called from both T and K (the application may deliver either), and idempotent.
  void observe_key_down(const KeyAction &action);

  // Candidate-callback entry point (real frontend only). Runs the same admission
  // and ordered Core settlement as a real key dispatch, minus the physical-key
  // eligibility answers, and only against a currently displayed, unfenced page.
  SemanticDecision begin_candidate_action(CandidateAction action, std::int32_t index);

  /// Moves the engine's candidate cursor left (-1) or right (+1) in the automatic scrolling
  /// window. Returns false when this key must keep its ordinary meaning — no window is
  /// displayed, it is not a scrolling one, or the move would leave the list — in which case
  /// the caller dispatches the key as it always did, which is also how pinyin-string editing
  /// stays reachable.
  bool begin_candidate_cursor(int step, SemanticDecision &decision);

  // --- real edit observation settlement (called by TSF edit sessions) ---

  // EFFECT: propose at the watermark, then (after grant+revalidation) open the
  // single execution ticket immediately before the real mutation.
  Result propose_effect(Key key);
  std::optional<Ticket> open_effect(Key key);
  Result settle_effect(Ticket ticket, EditResult observed);

  // STATE: consume with the observed edit result.
  Result settle_state(Key key, EditResult observed);

  // Genuine-PASS barrier (D072 §7.2): Clear lets the key pass; anything else
  // requires the caller to drain (drain_work) or explicitly cancel.
  Pass pass_probe() const;

  // Whether the TSF shell may claim this key in OnTestKeyDown right now.
  //
  // Bare Shift is always admitted (R39), so Fcitx can see a modifier-only toggle.
  // R53 rule 1 uses a cached activity report from the live link. The report means
  // the context has been active before; after toggling off, the first character
  // takes the off-state pass-through path and supplies the false report.
  // Character-less keys use their own gates: R53 rule 2 declines idle function
  // and media keys, R36/R37 gate editing keys, and R71 gates Tab, Escape, PageUp,
  // PageDown and Insert on a non-empty buffer or panel, including aux-only text.
  // Every other key keeps exactly the admission this shell had before these rules. The
  // narrowness matters in both directions: a claim made in T cannot be retracted in K, so an
  // application that honours only T loses a key the engine handed back (Notepad-- 3.4 lost
  // Return, R36; WeChat lost the editing keys, R37; Explorer lost F2 and F5, R53). What a
  // rule gives up is a configured Fcitx binding on one of those keys, which the stopgap
  // accepts and the full key matrix is measuring.
  bool engine_has_work_for(const KeyAction &action) const;

  // The unresolved effect to drain synchronously before allowing PASS, if any.
  std::optional<PendingWork> drain_work();

  // End of the PASS key path after a successful drain (or Clear probe).
  // Returns the pass verdict: true = genuine PASS (not eaten).
  bool finish_pass();

  // §7.3 recovery disposition: explicitly cancel the current key; never a fake
  // PASS. Returns the cancelled key.
  Key cancel_pass_recovery();

  // Fallback queue after a refused synchronous session (state or effect).
  void enqueue_state(Key key, std::string text,
                     std::optional<FormattedPreedit> preedit = std::nullopt);
  void enqueue_effect(Key key, std::string text, std::optional<std::uint32_t> cursor = {},
                      std::string pass_over = {}, bool motion = false);
  bool arm_close(Key key, std::optional<Key> reset) {
    if (pending_.empty() || pending_.front().key != key)
      return false;
    pending_.front().closing_only = true;
    pending_.front().satisfied_reset = reset;
    return true;
  }
  const std::vector<PendingWork> &pending() const { return pending_; }
  // Async execution: settles queued STATE work latest-wins — every pending
  // state key receives the same observed result in FIFO order.
  void settle_queued_states(EditResult observed);
  // Rejects a key whose requests were denied. Returns Core's result; only an
  // accepted rejection can release a dependency on the lost projection.
  Result reject_unadmitted(Key key);
  // Drops explicitly settled work from this context's FIFO. Leaves pending
  // work in order. No effect for an empty queue.
  void discard_settled_work();
  // Settles a queued state with its observed write result. Removes it from
  // the FIFO only after Core accepts the outcome and returns Core's status.
  Result settle_front_state(Key key, EditResult observed);
  // Retire only observed terminals without uncertainty or queued references.
  void retire_terminals();
  bool state_applicable(Key key) const;

  // Effect settled Applied ends the composition projection: raw buffer resets.
  void note_composition_reset();
  // External composition termination (app-side): projection resets; queued
  // work is explicitly settled (cancel), never silently dropped.
  void note_composition_terminated();
  // Run the reset that termination armed, on the Host context this controller is bound to.
  // The single door for it: the same `Backend::reset` the key path makes, and nothing else may
  // clear the intent. Idempotent by construction — an empty intent issues nothing and reports
  // `issued=false` — so a deferred wake-up, a boundary that flushed first, and the next key cannot
  // reset the same context twice. `ResetSource::Key` logs nothing (that path already has its
  // own lines). Evict requests a final reset even without a pending intent. Every other
  // source logs one content-free `BACKEND_RESET` line, because a reset
  // that runs outside the key path is worth seeing in the log.
  ResetFlush flush_backend_reset(ResetSource source);
  // Whether a reset is armed. Observability only: the flush answers the flag itself, so no
  // caller needs to read it first to stay correct.
  bool backend_reset_pending() const { return backend_reset_pending_; }
  const std::string &raw_buffer() const { return buffer_; }

  // The panel snapshot (candidate page + panel rows) the last admitted dispatch
  // projected, or nullopt when nothing is displayed (nothing projected, or a
  // panel_empty() snapshot acted as the hide signal). The renderer consumes this;
  // it is display text, not semantic state.
  const std::optional<CandidatePage> &displayed_page() const { return displayed_page_; }

  // Discontinuity plumbing (context replacement), delegated to Core.
  Result replace_context(std::uint64_t context_id);
  void destroy();

  // --- Stage 4B link/incarnation readiness (real frontend only) ---
  //
  // "Semantic ready" is not "pipe connected": it requires an established
  // protocol incarnation AND a context binding established for that same
  // incarnation and connection.
  bool semantic_ready() const;
  bool prepare_entry(EntryFacts facts, bool from_key);
  using FocusReader = bool (*)(std::string_view);
  void set_pair_focus_reader(FocusReader reader) { pair_focus_reader_ = reader; }
#ifdef FUSION_TSF_COM_FIXTURE
  void fixture_motion_client() { pair_focus_class_.emplace(); }
#endif
  bool uses_pair_motion() const { return pair_focus_class_.has_value(); }
  bool pair_target_matches() const {
    return pair_focus_class_ && (pair_focus_class_->empty() ||
           (pair_focus_reader_ && pair_focus_reader_(*pair_focus_class_)));
  }
  bool pair_idle() const { return !engine_has_composition_work(); }
  // Current link identity, for observability and tests.
  LinkStatus link_status() const;

  // R76 input indicator read-only projection of this context's mode sample.
  // Purely local: never connects, binds, probes, resets or queries the engine.
  // `host_link_established` is false when link loss, incompatibility or bind/reset
  // refusal has been observed (display row 3 -> 英); `mode` is this binding's
  // still-valid sample or nullopt (display row 5 -> BrandOnly). Never read by T/K,
  // admission, composition, recovery or context_was_active.
  struct IndicatorModeView {
    bool host_link_established = false;
    std::optional<std::uint8_t> mode;
  };
  IndicatorModeView indicator_mode_view();

  Core &core() { return core_; }
  Host &host() { return host_; }
  std::uint64_t context_id() const { return id_; }

private:
  std::uint64_t state_dependency_ = 0;
  std::size_t recovery_reserve_;
  std::uint64_t id_;
  std::uint64_t lifetime_;
  Core core_;
  Host host_;
  fusion::test::MockBackend *backend_ = nullptr;
  Backend *real_backend_ = nullptr;
  bool backend_ready_ = false;
  bool backend_reset_pending_ = false;
  // Identity of the incarnation/connection this controller is bound to. 0 means
  // "not bound to any incarnation".
  std::uint64_t bound_incarnation_ = 0;
  std::uint64_t bound_connection_ = 0;
  std::uint64_t next_stimulus_ = 1;
  // The popup's current row capacity, updated whenever it lays a page out.
  std::int32_t window_rows_ = 0;
  // The Shift key whose physical press was last observed (T or K); 0 when none. Only a
  // physical fact: it never claims the engine received anything.
  std::uint32_t shift_pressed_keysym_ = 0;
  // The press the engine actually received, with the binding and link it belongs to. A
  // key-up may settle only this, and only while that same link is current, so a release
  // can never cross a policy refusal, a failed send, a reconnect or a Host change.
  struct ShiftPress {
    std::uint32_t keysym = 0;
    std::uint64_t context = 0;
    std::uint64_t incarnation = 0;
    std::uint64_t generation = 0;
    void reset() { *this = ShiftPress{}; }
  };
  ShiftPress shift_forwarded_;
  SemanticDecision begin_real_key(const KeyAction &action, bool policy_allows,
                             const std::function<bool()> &clear_stale);
  // The composition-state work that makes a gated key engine work: raw input, a projected
  // page, queued frontend work, an unresolved pass barrier. The Mock Backend answers true
  // so the development fixture keeps its previous routing.
  bool engine_has_composition_work() const;
  // R53 rule 2: the character-less keys the pinned engine forwards with nothing composing
  // (the function row, Apps, PrintScreen, Pause, ScrollLock and the browser/volume/media/launch
  // block). Only a key the classification carries no character for is in the set, so a letter
  // is never refused by it — `VK_SCROLL` is 0x91 in winuser.h and has nothing to do with 0x45.
  // Measured in stage3c under the engine's default configuration, not inferred from the key
  // class.
  static bool idle_forwarded_noncharacter(const KeyAction &action);
  // Whether this key is engine work only while a composition has something for it: the
  // editing/navigation keys Fcitx handles inside its non-empty-input branch, plus Return
  // (R36). Measured against the pinned engine in stage3c, not inferred from the key class.
  static bool editing_key_needs_composition(const KeyAction &action);
  // A number key selects a candidate only while a page is on screen — top row and keypad
  // alike, measured in stage3c. Told apart by the translated keysym, so the punctuation
  // Shift puts on those keys keeps its own routing. Kept apart from the composition gate
  // above because the page, not the composition, is the oracle.
  static bool is_candidate_digit(const KeyAction &action);
  bool digit_selects_a_candidate(const KeyAction &action) const;
  // Shared real-frontend tail: dispatch one stimulus, validate the returned
  // batch, own the ordered Core records, and project any candidate snapshot.
  // Used by both the key and the candidate-action paths.
  // `claimed_in_t` is the T answer for a key-down: the shell may only deliver a character
  // the engine declined when it had claimed that key in the first place.
  void dispatch_real(BackendStimulus stimulus, SemanticDecision &decision,
                     bool claimed_in_t = false);
  // Drop the displayed candidate projection (hide). The fence is no longer
  // meaningful once there is no page to fence.
  void clear_displayed_page();
  // Bounded reconnect + incarnation/connection fencing + context (re)bind.
  bool ensure_semantic_ready();
  // The previous incarnation's Host-provided semantic projection is not current
  // STATE for the new one. Ownership/uncertainty accounting is NOT touched.
  void fence_previous_incarnation();
  bool stale_projection_ = false;
  std::string buffer_;
  std::vector<PendingWork> pending_;
  // Currently displayed candidate page projection and the identity of the dispatch
  // that produced it. page_present_ is false both when nothing was ever projected
  // and when the latest projection had nothing to display (the hide signal); only
  // a present, unfenced page with candidate slots can be acted on.
  std::optional<CandidatePage> displayed_page_;
  PageFence displayed_fence_;
  bool page_present_ = false;
  // R53 rule 1: the Host's activity report for this context. The report usually
  // reflects whether the context has ever been active. The off-state character
  // pass-through reports false. A candidate action carries no key event, so its
  // `context_was_active` is the field's default and not an answer.
  //
  // The answer belongs to the Host that reported it. A restart leaves this shell holding a fact
  // about a context that no longer exists, and another context on the shared backend can
  // reconnect it without this one ever reaching fence_previous_incarnation() — so the link
  // identity travels with the answer, and a mismatch means "unknown", i.e. today's admission.
  struct CachedMode {
    std::optional<bool> active;
    std::uint64_t host_incarnation = 0;
    std::uint64_t connection_generation = 0;
  };
  ApplicationInput preceding_ = ApplicationInput::None;
  CachedMode cached_mode_;
  FocusReader pair_focus_reader_ = nullptr;
  std::optional<std::string> pair_focus_class_;
  // R53 fallback compares two key reports. Entry admission alone cannot
  // turn a transport failure into an engine transition (D092 cleanup).
  std::optional<bool> last_key_active_;

  // Whether `cached_mode_` was learned under the Host the link is talking to now. False when
  // nothing has been learned yet, when there is no real backend, and when the link has moved.
  bool cached_mode_is_current() const;

  // R76 indicator observation for one accepted binding. Kept strictly apart from
  // `cached_mode_` (R53 admission cache) and `context_was_active`. Discarded on
  // reset until another sample, replaced by a new accepted bind, and dropped on
  // eviction/teardown/unbind/link invalidation or identity mismatch.
  struct ModeSample {
    std::uint8_t mode = 0;
    std::uint64_t backend_session_id = 0;
    Binding binding{};
    std::uint64_t stimulus_id = 0; // 0 for a bind observation, >=1 for Send
    std::uint64_t host_incarnation = 0;
    std::uint64_t connection_generation = 0;
  };
  std::optional<ModeSample> mode_sample_;
  // Bumped whenever the sample is invalidated/replaced or the binding lifecycle
  // breaks, so a reply returning after a re-entrant call cannot publish a stale
  // observation over newer state.
  std::uint64_t mode_epoch_ = 0;
  bool indicator_refusal_observed_ = false;
  void invalidate_mode_sample();
  void record_bind_mode_sample(std::uint8_t mode, const LinkStatus &link);
  void record_send_mode_sample(const BackendBatch &batch, const BackendStimulus &stimulus,
                               const LinkStatus &link_before, std::uint64_t session_before,
                               std::uint64_t epoch_before);
};

} // namespace fusion::tsf
