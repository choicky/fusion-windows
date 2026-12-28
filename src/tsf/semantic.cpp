#include "tsf/semantic.hpp"
#include "tsf/key_sample.hpp"

#include "fusion/text_utf16.hpp"

#include <algorithm>
#include <chrono>

#include <utility>

namespace fusion::tsf {

namespace {

// UNFROZEN engineering constant: upper bound of one bounded reconnect attempt
// (transport connect + one Hello round trip) on the key/context path. A missing
// Host fails the transport open immediately, so this bound is only reached when
// the pipe exists but cannot be served.
constexpr auto kLinkTimeout = std::chrono::milliseconds(200);

// A backend that reports no incarnation has no transport to fence: the Stage 4A
// single-bind lifecycle applies unchanged.
bool incarnation_tracked(const LinkStatus &link) {
  return link.host_incarnation != 0 || link.connection_generation != 0;
}

// The character a forwarded key carries, in UTF-8, or nothing when the key is not text.
// The keysym is the translated one (`translate_key`), so this is the character the user's
// own layout produced — the keypad and the top row included, and Shift included — and not a
// guess made from the virtual key. `character` is only the raw-input fallback: for a shifted
// digit it still holds the unshifted digit, which is not what the user pressed.
std::optional<std::string> forwarded_character(const BackendStimulus &stimulus) {
  const std::uint32_t keysym = stimulus.keysym;
  std::uint32_t code = 0;
  // translate_key encodes every character below 0x100 as the keysym itself, so the printable
  // Latin-1 range is a direct code point as well: a digit-row key that produces "é" carries
  // 0xe9, and taking the raw-input fallback there would deliver the unshifted digit instead.
  // 0x7f..0x9f stay out — DEL and the C1 controls are not text.
  if ((keysym >= 0x20 && keysym < 0x7f) || (keysym >= 0xa0 && keysym <= 0xff))
    code = keysym;
  else if ((keysym & 0xff000000u) == 0x01000000u)
    code = keysym & 0x00ffffffu;
  else if (stimulus.character != 0)
    code = static_cast<unsigned char>(stimulus.character);
  if (code == 0)
    return std::nullopt;
  std::string text;
  if (code < 0x80) {
    text.push_back(static_cast<char>(code));
  } else if (code < 0x800) {
    text.push_back(static_cast<char>(0xc0 | (code >> 6)));
    text.push_back(static_cast<char>(0x80 | (code & 0x3f)));
  } else if (code < 0x10000) {
    text.push_back(static_cast<char>(0xe0 | (code >> 12)));
    text.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
    text.push_back(static_cast<char>(0x80 | (code & 0x3f)));
  } else {
    text.push_back(static_cast<char>(0xf0 | (code >> 18)));
    text.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3f)));
    text.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
    text.push_back(static_cast<char>(0x80 | (code & 0x3f)));
  }
  return text;
}

// R53: whether this stimulus is a key the engine evaluates — a press or a release. The
// candidate actions (select, paging, cursor move) act on a list the engine already produced;
// they carry no key identity, and the Host's is_candidate_action branch never reports a
// context state for one, so a batch answering a candidate action says nothing about the mode.
bool is_key_stimulus(BackendStimulus::Type type) {
  switch (type) {
  case BackendStimulus::Type::SelectCandidate:
  case BackendStimulus::Type::SelectCandidateGlobal:
  case BackendStimulus::Type::PageNext:
  case BackendStimulus::Type::PagePrev:
  case BackendStimulus::Type::CursorPrev:
  case BackendStimulus::Type::CursorNext:
    return false;
  default:
    return true;
  }
}

} // namespace

SemanticController::SemanticController(std::uint64_t context_id, std::size_t capacity,
                                       fusion::test::MockBackend &backend,
                                       std::size_t recovery_reserve)
    : recovery_reserve_(recovery_reserve), id_(context_id), lifetime_(1),
      core_(Binding{context_id, 1, 1}, capacity), host_(core_), backend_(&backend) {}

SemanticDecision SemanticController::begin_key(const KeyAction &action, bool policy_allows,
                                               const std::function<bool()> &clear_stale) {
  if (action.release)
    return release_key(action); // a release is never a key-down
  if (real_backend_)
    return begin_real_key(action, policy_allows, clear_stale);
  SemanticDecision decision;
  // Raw-buffer projection first; the Mock Backend consumes the symbolic input.
  // Buffer edits are reverted if ownership admission fails, so a fail-open key
  // leaves the projection untouched.
  std::string symbolic;
  Kind kind = Kind::State;
  const std::string original_buffer = buffer_;
  bool buffer_changed = false;
  switch (action.type) {
  case KeyAction::Type::AppendChar:
    if (buffer_.size() >= 256) { // fixture payload bound, not production policy
      decision.route = SemanticDecision::Route::FailOpen;
      decision.symbolic = "payload-bound";
      return decision;
    }
    buffer_ += action.ch;
    buffer_changed = true;
    symbolic = "preedit:" + buffer_;
    kind = Kind::State;
    break;
  case KeyAction::Type::Backspace:
    if (buffer_.empty()) {
      symbolic = "backspace"; // not in the Stage 2 vocabulary: genuine PASS
    } else {
      buffer_.pop_back();
      buffer_changed = true;
      symbolic = "preedit:" + buffer_;
    }
    break;
  case KeyAction::Type::Commit:
    if (buffer_.empty()) {
      symbolic = "space"; // not in the Stage 2 vocabulary: genuine PASS
    } else {
      symbolic = "commit:" + buffer_;
      kind = Kind::Effect;
    }
    break;
  case KeyAction::Type::Reject:
    if (buffer_.empty()) {
      symbolic = "escape"; // not in the Stage 2 vocabulary: genuine PASS
    } else {
      symbolic = "reject:" + buffer_;
      kind = Kind::Effect; // rejection settles an owned effect key
    }
    break;
  case KeyAction::Type::Pass:
    symbolic = "unmapped";
    break;
  }

  decision.symbolic = symbolic;
  const bool unowned =
      action.type == KeyAction::Type::Pass ||
      ((action.type == KeyAction::Type::Backspace || action.type == KeyAction::Type::Commit ||
        action.type == KeyAction::Type::Reject) &&
       original_buffer.empty());
  if (unowned) {
    decision.intent = backend_->respond(symbolic).intent;
    decision.route = SemanticDecision::Route::Pass;
    decision.eaten = false;
    return decision;
  }

  // Windows fixture classification selects ownership before backend intent.
  // Before this point the key can still
  // fail open (D072 §4: fail-open is allowed before ownership).
  const bool capacity_allows = core_.records().size() + recovery_reserve_ < core_.capacity();
  std::optional<Key> owned = core_.own(kind, policy_allows && capacity_allows);
  if (!owned) {
    if (buffer_changed) {
      // Revert the projection so it matches the un-owned reality: the symbolic
      // input still carries the pre-edit buffer from before this key.
      buffer_ = original_buffer;
    }
    decision.route = SemanticDecision::Route::FailOpen;
    decision.eaten = false;
    return decision;
  }
  decision.key = owned;
  decision.eaten = true;
  const fusion::test::Response response = backend_->respond(symbolic);
  decision.intent = response.intent;
  decision.text = response.text;

  switch (response.intent) {
  case Intent::Preedit:
    state_dependency_ = owned->sequence;
    decision.route = SemanticDecision::Route::State;
    break;
  case Intent::Commit:
    decision.route = SemanticDecision::Route::Effect;
    break;
  case Intent::Reject:
    // Failure after ownership: explicit no-effect terminal, never PASS.
    decision.route = SemanticDecision::Route::Reject;
    (void)host_.reject(*owned);
    buffer_.clear();
    break;
  case Intent::Pass:
    decision.route = SemanticDecision::Route::Reject;
    (void)host_.reject(*owned);
    buffer_ = original_buffer;
    break; // unexpected PASS after ownership is a failure terminal
  }
  return decision;
}

SemanticController::SemanticController(std::uint64_t context_id, std::size_t capacity,
                                       Backend &backend, std::size_t recovery_reserve)
    : recovery_reserve_(recovery_reserve), id_(context_id), lifetime_(1),
      core_(Binding{context_id, 1, 1}, capacity), host_(core_), real_backend_(&backend) {
  std::uint8_t bind_mode = 0;
  backend_ready_ = backend.bind_with_mode(core_.binding(), bind_mode);
  indicator_refusal_observed_ = !backend_ready_;
  if (backend_ready_) {
    const LinkStatus link = backend.link_status();
    bound_incarnation_ = link.host_incarnation;
    bound_connection_ = link.connection_generation;
    record_bind_mode_sample(bind_mode, link);
  }
}

LinkStatus SemanticController::link_status() const {
  if (!real_backend_)
    return LinkStatus{LinkState::Established, 0, 0};
  return real_backend_->link_status();
}

bool SemanticController::semantic_ready() const {
  if (!real_backend_)
    return false;
  const LinkStatus link = real_backend_->link_status();
  if (link.state != LinkState::Established)
    return false;
  if (!incarnation_tracked(link))
    return backend_ready_; // in-process backend: Stage 4A single-bind readiness
  return backend_ready_ && bound_incarnation_ == link.host_incarnation &&
         bound_connection_ == link.connection_generation;
}

bool SemanticController::prepare_entry(EntryFacts facts, bool from_key) {
  if (!real_backend_)
    return true;
  // Only a key can initiate recovery. A failed exchange cannot fall through
  // into a second synchronous attempt in begin_real_key.
  if (!semantic_ready() && (!from_key || !ensure_semantic_ready()))
    return false;
  if (const auto reset = flush_backend_reset(ResetSource::FocusOut); reset.issued && !reset.ok)
    return false;
  const auto link = link_status();
  const auto epoch = mode_epoch_;
  facts.pending |= !pending_.empty() || engine_has_composition_work();
  pair_focus_class_.reset();
  const auto state = real_backend_->enter(core_.binding(), facts);
  if (!state || epoch != mode_epoch_ || !semantic_ready())
    return false;
  pair_focus_class_ = state->pair_focus_class;
  cached_mode_ = CachedMode{state->active, link.host_incarnation, link.connection_generation};
  record_bind_mode_sample(state->mode, link);
  return true;
}

void SemanticController::fence_previous_incarnation() {
  pair_focus_class_.reset();
  stale_projection_ = true;
  // Host-provided semantic projection from the previous incarnation must never
  // become current STATE for the new one (D072 §23 "zero stale resurrection").
  buffer_.clear();
  state_dependency_ = 0;
  // A deferred reset intent belonged to the connection that is gone.
  backend_reset_pending_ = false;
  // A press the previous connection received is not one this one may settle.
  shift_forwarded_.reset();
  shift_pressed_keysym_ = 0;
  // R53: the previous connection's cached activity report does not describe this instance.
  // A new Host starts from the profile, so the shell is back to knowing nothing about this
  // context until its first batch speaks for it.
  cached_mode_ = CachedMode{};
  last_key_active_.reset();
  invalidate_mode_sample();
  // The previous incarnation's candidate page is not the new one's projection;
  // it must not be displayed or acted on after the link moved.
  clear_displayed_page();
  // Deliberately NOT cleared: Core records, uncertainty and the pending
  // materialization queue. An unresolved/indeterminate EFFECT stays owned and
  // auditable (P0-A/P0-B), and a callback that was received but never issued to
  // the document is still owed to the document authority. Neither is replayed
  // against the new incarnation.
}

void SemanticController::clear_displayed_page() {
  displayed_page_.reset();
  displayed_fence_ = PageFence{};
  page_present_ = false;
}

bool SemanticController::ensure_semantic_ready() {
  // Bounded reconnect. Failure is fail-open before ownership, never a semantic
  // verdict and never a replay of earlier work.
  if (!real_backend_->ensure_link(kLinkTimeout)) {
    indicator_refusal_observed_ = true;
    return false;
  }

  const LinkStatus link = real_backend_->link_status();
  if (link.state != LinkState::Established) {
    indicator_refusal_observed_ = true;
    return false;
  }
  if (!incarnation_tracked(link)) {
    indicator_refusal_observed_ = !backend_ready_; // in-process backend: no incarnation to fence
    return backend_ready_;
  }

  const bool moved = bound_incarnation_ != link.host_incarnation ||
                     bound_connection_ != link.connection_generation;
  if (moved) {
    if (bound_incarnation_ != 0 || bound_connection_ != 0)
      fence_previous_incarnation();
    // A binding belongs to one incarnation and connection; it is never carried
    // across either.
    backend_ready_ = false;
  }
  if (!backend_ready_) {
    // CONTEXT REBIND (D072 §13): readiness for this context requires an
    // established binding on the current incarnation/connection.
    std::uint8_t rebind_mode = 0;
    backend_ready_ = real_backend_->bind_with_mode(core_.binding(), rebind_mode);
    if (backend_ready_) {
      const LinkStatus link_after = real_backend_->link_status();
      bound_incarnation_ = link.host_incarnation;
      bound_connection_ = link.connection_generation;
      // Rebind replaces the sample only when the link did not move during bind.
      if (link_after.state == LinkState::Established &&
          link_after.host_incarnation == link.host_incarnation &&
          link_after.connection_generation == link.connection_generation)
        record_bind_mode_sample(rebind_mode, link);
    } else {
      bound_incarnation_ = 0;
      bound_connection_ = 0;
      invalidate_mode_sample();
    }
  }
  indicator_refusal_observed_ = !backend_ready_;
  return backend_ready_;
}

bool SemanticController::routes_key(const KeyAction &action) const {
  // Key-class eligibility only. Readiness is deliberately not part of it: it is
  // re-established by the key-first entry gate or the K path. An application
  // that consults T skips K after a FALSE, so a readiness term here would leave a
  // non-ready context unrecoverable in such applications. K still requires
  // readiness before admission and fails open without it.
  if (real_backend_)
    return !action.modified && (action.keysym != 0 || action.type != KeyAction::Type::Pass ||
                                action.virtual_key == kVkReturn);
  return action.type == KeyAction::Type::AppendChar ||
         (action.type != KeyAction::Type::Pass && !buffer_.empty());
}

SemanticDecision SemanticController::begin_real_key(const KeyAction &action, bool policy_allows,
                                               const std::function<bool()> &clear_stale) {
  SemanticDecision decision;
  observe_key_down(action);
  if (!policy_allows) {
    decision.route = SemanticDecision::Route::FailOpen;
    return decision;
  }
  // Reconnect + incarnation fencing + rebind happen before any ownership
  // admission, so a failed reconnect can only fail open.
  // Remember the fence across a failed rebind and non-key observations.
  // Only the TSF shell knows whether a document projection still exists.
  auto *sample = KeySample::current;
  const auto start = sample ? sample->clock() : 0;
  const bool ready = ensure_semantic_ready();
  if (sample) {
    sample->link += sample->clock() - start;
    sample->link_failed = !ready && real_backend_->link_status().state != LinkState::Established;
  }
  if (!ready || (stale_projection_ && clear_stale && !clear_stale())) {
    decision.route = SemanticDecision::Route::FailOpen;
    return decision;
  }
  stale_projection_ = false;
  if (backend_reset_pending_)
    flush_backend_reset(ResetSource::Key);
  if (!backend_ready_ || !real_backend_->healthy()) {
    decision.route = SemanticDecision::Route::FailOpen;
    return decision;
  }
  retire_terminals();
  if (!routes_key(action)) {
    application_handled(action);
    decision.route = SemanticDecision::Route::FailOpen;
    return decision;
  }
  // The automatic scrolling window has columns, so its left and right arrows move the engine's
  // own candidate cursor. Everywhere else — 竖排, 横排, no page at all — and at the ends of the
  // list, the keys keep exactly the meaning they had, which is also how the pinyin string
  // stays editable with them.
  if (!action.modified && (action.keysym == kKeysymLeft || action.keysym == kKeysymRight)) {
    if (begin_candidate_cursor(action.keysym == kKeysymRight ? 1 : -1, decision))
      return decision;
  }
  BackendStimulus stimulus{core_.binding(), next_stimulus_++};
  stimulus.window_rows = window_rows_;
  switch (action.type) {
  case KeyAction::Type::AppendChar:
    stimulus.type = BackendStimulus::Type::Character;
    stimulus.character = action.ch;
    break;
  case KeyAction::Type::Commit:
    stimulus.type = BackendStimulus::Type::Space;
    break;
  case KeyAction::Type::Backspace:
    stimulus.type = BackendStimulus::Type::Backspace;
    break;
  case KeyAction::Type::Reject:
    stimulus.type = BackendStimulus::Type::Escape;
    break;
  case KeyAction::Type::Pass:
    if (action.modified || (!action.keysym && action.virtual_key != kVkReturn))
      return decision;
    stimulus.type = BackendStimulus::Type::Return;
    break;
  }
  stimulus.keysym = action.keysym;
  stimulus.modifiers = action.modifiers;
  // Reserve room for the bounded frontend callback list before invoking Fcitx.
  // This is resource admission, not a prediction of semantic consumption.
  constexpr std::size_t callback_bound = frontend_operation_bound;
  if (core_.records().size() + callback_bound + recovery_reserve_ > core_.capacity() ||
      core_.probe_pass() == Pass::RecoveryRequired) {
    decision.route = SemanticDecision::Route::FailOpen;
    return decision;
  }
  decision.symbolic = "fcitx:" + std::to_string(stimulus.keysym);
  // A bare modifier is transparent even if the corresponding release toggles the engine.
  if (!modifier_identity(action.virtual_key, 0, false)) {
    stimulus.preceding = preceding_;
    preceding_ = ApplicationInput::None;
  }
  dispatch_real(stimulus, decision, engine_has_work_for(action));
  if (decision.forward)
    application_handled(action);
  if ((action.keysym == kKeysymShiftL || action.keysym == kKeysymShiftR) &&
      decision.route != SemanticDecision::Route::CancelledRecovery &&
      decision.backend_session_id != 0) {
    // The engine really received this press, on this binding and this link: that, and only
    // that, is what a later release may settle.
    shift_forwarded_ = ShiftPress{action.keysym, core_.binding().context, bound_incarnation_,
                                  bound_connection_};
  }
  return decision;
}

bool SemanticController::routes_release(const KeyAction &action) const {
  // Only the two Shift keys are relayed. They are the modifier-only keys the pinned
  // engine can interpret, and the ones its own Hotkey/AltTriggerKeys is configured with;
  // which keys actually toggle stays Fcitx's decision, taken from its configuration.
  if (!real_backend_)
    return false; // the Mock fixture has no engine state to toggle
  if (action.keysym != kKeysymShiftL && action.keysym != kKeysymShiftR)
    return false;
  // The release belongs to a press the engine actually received — not to a press this
  // shell merely observed — and only if nothing else was pressed in between: Fcitx
  // settles a modifier-only binding on the release of a press that was not followed by
  // another key, and the one fact it cannot observe here is a press it never received (a
  // Shift+letter combination is the application's own text). Delivering the release of
  // such a press would present a combination as a lone modifier and toggle on it.
  if (shift_forwarded_.keysym == 0 || shift_forwarded_.keysym != action.keysym)
    return false;
  // A binding belongs to one context, incarnation and connection (D072 §13). A release
  // that arrives after the link moved must not settle anything in the new instance, and
  // must never be the reason a context is re-bound: `release_key` deliberately does not
  // reconnect.
  if (shift_forwarded_.context != core_.binding().context || !backend_ready_)
    return false;
  const LinkStatus link = real_backend_->link_status();
  if (link.state != LinkState::Established || link.host_incarnation != shift_forwarded_.incarnation ||
      link.connection_generation != shift_forwarded_.generation)
    return false;
  return real_backend_->healthy();
}

void SemanticController::observe_key_down(const KeyAction &action) {
  if (!real_backend_)
    return;
  // The physical fact only: this key-down either starts the press a modifier-only release
  // may settle, or ends every earlier press by making it a combination. It is NOT proof
  // that the engine received the press — that is recorded after a successful dispatch
  // (`shift_forwarded_`), so a T-only delivery, a policy refusal or a failed send cannot
  // manufacture one.
  if (action.keysym == kKeysymShiftL || action.keysym == kKeysymShiftR) {
    shift_pressed_keysym_ = action.keysym;
    return; // a repeat of the same press leaves the forwarded fact alone
  }
  shift_pressed_keysym_ = 0;
  shift_forwarded_.reset();
}

bool SemanticController::release_admissible(const KeyAction &action) const {
  if (!routes_release(action))
    return false;
  // The release's reply is document work and it settles through the one ordered path, so it
  // needs the same two resources a key-down does: room in the bounded ledger, and a pass
  // barrier that is clear. A release that arrives while the barrier is up is dropped rather
  // than settled out of order — the engine's own ModifierOnlyKeyTimeout expires the press.
  constexpr std::size_t callback_bound = frontend_operation_bound;
  return core_.records().size() + callback_bound + recovery_reserve_ <= core_.capacity() &&
         core_.probe_pass() != Pass::RecoveryRequired && pass_probe() == Pass::Clear;
}

SemanticDecision SemanticController::release_key(const KeyAction &action) {
  SemanticDecision decision;
  // Defence in depth: the callers ask `release_admissible` first, and this guard keeps the
  // ledger and the link safe even if a future caller forgets to.
  if (!release_admissible(action))
    return decision;
  // One release settles one press: retire the fact first, so a repeated or duplicated
  // key-up cannot make the engine settle the same binding twice.
  shift_forwarded_.reset();
  shift_pressed_keysym_ = 0;
  BackendStimulus stimulus{core_.binding(), next_stimulus_++};
  stimulus.window_rows = window_rows_;
  stimulus.type = BackendStimulus::Type::KeyRelease;
  stimulus.keysym = action.keysym;
  stimulus.modifiers = action.modifiers;
  decision.symbolic = "release:" + std::to_string(stimulus.keysym);
  dispatch_real(stimulus, decision);
  return decision;
}

SemanticDecision SemanticController::begin_candidate_action(CandidateAction action,
                                                            std::int32_t index) {
  SemanticDecision decision;
  // Candidate actions exist only on the real frontend: the Mock Backend has no
  // candidate list, so there is nothing to project and nothing to select.
  if (!real_backend_) {
    decision.route = SemanticDecision::Route::FailOpen;
    return decision;
  }
  if (!ensure_semantic_ready()) {
    decision.route = SemanticDecision::Route::FailOpen;
    return decision;
  }
  if (backend_reset_pending_)
    flush_backend_reset(ResetSource::Key);
  if (!backend_ready_ || !real_backend_->healthy()) {
    decision.route = SemanticDecision::Route::FailOpen;
    return decision;
  }
  // A candidate action is meaningful only against a currently displayed page. The
  // fence guard rejects a page whose dispatch identity no longer matches the live
  // session/binding/incarnation/connection, so a stale page is never acted on.
  // A panel showing only text rows (aux/panel preedit) has no candidate slot.
  if (!page_present_ || !displayed_page_ || displayed_page_->empty()) {
    decision.route = SemanticDecision::Route::FailOpen;
    return decision;
  }
  const LinkStatus link = real_backend_->link_status();
  if (displayed_fence_.backend_session_id != real_backend_->session_id() ||
      displayed_fence_.binding != core_.binding() ||
      displayed_fence_.host_incarnation != link.host_incarnation ||
      displayed_fence_.connection_generation != link.connection_generation) {
    clear_displayed_page();
    decision.route = SemanticDecision::Route::FailOpen;
    return decision;
  }
  // The engine re-checks bounds against its current list; this rejects a hit
  // outside the page the user was actually shown before the stimulus is sent.
  if (action == CandidateAction::Select &&
      (index < 0 || static_cast<std::size_t>(index) >= displayed_page_->entries.size())) {
    decision.route = SemanticDecision::Route::FailOpen;
    return decision;
  }
  retire_terminals();
  constexpr std::size_t callback_bound = frontend_operation_bound;
  if (core_.records().size() + callback_bound + recovery_reserve_ > core_.capacity() ||
      core_.probe_pass() == Pass::RecoveryRequired) {
    decision.route = SemanticDecision::Route::FailOpen;
    return decision;
  }
  BackendStimulus stimulus{core_.binding(), next_stimulus_++};
  stimulus.window_rows = window_rows_;
  switch (action) {
  case CandidateAction::Select:
    // A cell of a scroll window can belong to an engine page the engine is not on, where a
    // page-local number does not exist; then the selection is addressed by the engine's own
    // global index, which the page already carries. A page shaped the ordinary way keeps
    // the page-local index it has always used.
    if (displayed_page_->arrangement == CandidateArrangement::Scroll &&
        displayed_page_->paging_known()) {
      const std::int32_t global = displayed_page_->global_index_of(
          static_cast<std::size_t>(index));
      if (global < 0) {
        decision.route = SemanticDecision::Route::FailOpen;
        return decision;
      }
      stimulus.type = BackendStimulus::Type::SelectCandidateGlobal;
      stimulus.candidate_index = global;
    } else {
      stimulus.type = BackendStimulus::Type::SelectCandidate;
      stimulus.candidate_index = index;
    }
    break;
  case CandidateAction::PageNext:
    stimulus.type = BackendStimulus::Type::PageNext;
    break;
  case CandidateAction::PagePrev:
    stimulus.type = BackendStimulus::Type::PagePrev;
    break;
  }
  // A non-key stimulus carries no key identity: keysym and modifiers stay zero.
  decision.symbolic = "candidate-action";
  dispatch_real(stimulus, decision);
  return decision;
}

bool SemanticController::begin_candidate_cursor(int step, SemanticDecision &decision) {
  if (real_backend_ == nullptr || step == 0)
    return false;
  // Only the automatic scrolling window has columns to move between. 竖排 and 横排 keep the
  // keys they have always had: this feature does not redefine them.
  if (!page_present_ || !displayed_page_ || displayed_page_->empty() ||
      displayed_page_->arrangement != CandidateArrangement::Scroll ||
      !displayed_page_->paging_known()) {
    return false;
  }
  // The same fence a candidate click passes: a page whose dispatch identity no longer matches
  // the live session must not move anything.
  const LinkStatus link = real_backend_->link_status();
  if (displayed_fence_.backend_session_id != real_backend_->session_id() ||
      displayed_fence_.binding != core_.binding() ||
      displayed_fence_.host_incarnation != link.host_incarnation ||
      displayed_fence_.connection_generation != link.connection_generation) {
    clear_displayed_page();
    return false;
  }
  const auto &page = *displayed_page_;
  const int cursor = page.cursor_index;
  if (cursor < 0 || cursor >= static_cast<int>(page.entries.size()))
    return false; // nothing highlighted: the key is not ours
  const int columns = page.page_size;
  if (columns <= 0)
    return false;
  const int rows = (static_cast<int>(page.entries.size()) + columns - 1) / columns;
  const bool window_ends_the_list = page.window_first_page + rows >= page.total_pages;
  // No wrap: at the right edge of the list a right step is refused here, so the key falls
  // through to the engine and keeps its pinyin-string meaning.
  if (step > 0 && window_ends_the_list && cursor >= static_cast<int>(page.entries.size()) - 1)
    return false;
  if (step < 0 && page.window_first_page == 0 && cursor <= 0)
    return false;
  if (core_.records().size() + frontend_operation_bound + recovery_reserve_ > core_.capacity() ||
      core_.probe_pass() == Pass::RecoveryRequired) {
    return false;
  }
  BackendStimulus stimulus{core_.binding(), next_stimulus_++};
  stimulus.window_rows = window_rows_;
  stimulus.type = step > 0 ? BackendStimulus::Type::CursorNext
                           : BackendStimulus::Type::CursorPrev;
  decision.symbolic = step > 0 ? "candidate-cursor-next" : "candidate-cursor-prev";
  dispatch_real(stimulus, decision);
  return decision.route != SemanticDecision::Route::FailOpen;
}

void SemanticController::dispatch_real(BackendStimulus stimulus,
                                       SemanticDecision &decision, bool claimed_in_t) {
  auto *sample = KeySample::current;
  const auto start = sample ? sample->clock() : 0;
  // R76 indicator identity fence: captured before send and rechecked after the
  // reply (and after any re-entry during dispatch work) before publishing mode.
  const LinkStatus indicator_link_before = real_backend_->link_status();
  const std::uint64_t indicator_session_before = real_backend_->session_id();
  const std::uint64_t indicator_epoch_before = mode_epoch_;
  // The Host chooses the rule. Sample the focused class anew for each key
  // and candidate dispatch, even when a tab switch caused no TSF entry.
  stimulus.pair_focus_matches = pair_focus_class_ && !pair_focus_class_->empty() &&
                                pair_target_matches();
  const auto batch = real_backend_->send(stimulus);
  if (sample)
    sample->finish_send(start, batch.transport_generated);
  decision.backend_session_id = batch.backend_session_id;
  decision.stimulus_id = batch.stimulus_id;
  decision.operation_count = batch.operations.size();
  bool valid = batch.backend_session_id == real_backend_->session_id() &&
               batch.binding == stimulus.binding && batch.stimulus_id == stimulus.stimulus_id &&
               batch.disposition != BackendBatch::Disposition::Reject &&
               batch.operations.size() <= frontend_operation_bound;
  bool original_forward = false;
  for (const auto &operation : batch.operations) {
    if (operation.type == BackendOperation::Type::CandidateSnapshot)
      continue; // presentation projection, not a document callback
    if (original_forward)
      valid = false; // no callback may follow the natural key
    if (operation.type == BackendOperation::Type::SetPreedit && operation.preedit) {
      // The preedit contract must map onto TSF positions as delivered: segments
      // tile the text and every boundary and the cursor sit on code points. A
      // projection that cannot is malformed, never silently re-interpreted.
      std::vector<Utf16Segment> segments;
      std::optional<std::size_t> cursor;
      valid = valid && project_preedit_utf16(operation.text, *operation.preedit, segments, cursor);
    }
    if (operation.type == BackendOperation::Type::ForwardKey) {
      valid = valid && operation.original_key;
      original_forward = true;
    }
  }
  if (!valid) {
    decision.key = core_.record_cancelled_recovery();
    decision.route = SemanticDecision::Route::CancelledRecovery;
    decision.eaten = true;
    decision.intent = Intent::Reject;
    backend_ready_ = real_backend_->reset(core_.binding());
    invalidate_mode_sample();
    indicator_refusal_observed_ = !backend_ready_;
    buffer_.clear();
    state_dependency_ = 0;
    clear_displayed_page();
    return;
  }
  const bool engine_declined =
      original_forward || batch.disposition == BackendBatch::Disposition::Forward;
  // R53 rule 1's cached activity report before this batch. The fallback below compares
  // the report T used for this key with the new batch's report.
  const std::optional<bool> context_was_active_before =
      cached_mode_is_current() ? last_key_active_ : std::nullopt;
  decision.forward = engine_declined;
  decision.transport_generated = batch.transport_generated;
  decision.eaten = !decision.forward;
  std::optional<CandidatePage> captured;
  for (const auto &operation : batch.operations) {
    if (operation.type == BackendOperation::Type::CandidateSnapshot) {
      captured = operation.page; // the page as of this dispatch; last snapshot wins
      continue;
    }
    if (operation.type == BackendOperation::Type::ForwardKey)
      continue; // the natural key is answered by the route, not a record
    const bool effect = operation.type == BackendOperation::Type::CommitText;
    auto key = core_.own(effect ? Kind::Effect : Kind::State, true);
    if (!key) { // reserved capacity and readiness were checked before dispatch
      decision.route = SemanticDecision::Route::CancelledRecovery;
      decision.eaten = true;
      for (const auto &work : decision.frontend)
        (void)host_.cancel(work.key);
      decision.frontend.clear();
      backend_ready_ = real_backend_->reset(core_.binding());
      invalidate_mode_sample();
      indicator_refusal_observed_ = !backend_ready_;
      clear_displayed_page();
      return;
    }
    decision.frontend.push_back({operation, *key});
    if (effect) {
      // Capture the actual preceding STATE dependency, including callbacks in
      // this dispatch. The existing Core gate delays execution until consumed.
      (void)core_.propose_effect(*key, state_dependency_);
    } else {
      state_dependency_ = key->sequence;
      buffer_ = operation.text;
    }
  }
  // Update the candidate projection only after the batch passed validation and
  // its records were admitted: a rejected dispatch must not resurrect a page. A
  // panel with nothing to display (CandidatePage::panel_empty(), not merely "no
  // candidates") is the hide signal — present in the decision, absent in the fence.
  if (captured) {
    decision.page = captured;
    const LinkStatus link = real_backend_->link_status();
    page_present_ = !captured->panel_empty();
    displayed_page_ = page_present_ ? captured : std::nullopt;
    displayed_fence_ = PageFence{batch.backend_session_id, stimulus.binding, batch.stimulus_id,
                                 link.host_incarnation, link.connection_generation};
  }
  // A key the engine declined cannot be handed back on this platform: the claim made in T
  // cannot be retracted, and an application that consults T alone never delivers the key
  // natively (R36 Return, R37 the editing keys, R44 the number keys). So when the engine
  // itself answers ForwardKey for a key that carries a printable character, the shell
  // delivers that character — the same character the Linux frontend would have passed to
  // the application. This path never synthesizes input. D098 permits only a separate,
  // guarded pair motion in TextService.
  //
  // Only for a key T claimed, and only when this context was already active: a key T leaves
  // alone (a digit, an idle editing key) keeps the route it had, the key that first activates
  // a context stays the application's, and the inactive-context pass-through is not an engine
  // decision at all.
  //
  // R53 stopgap, the first character after the toggle into English. The toggle's Shift
  // batch still reports `context_was_active`
  // true and the cached mode stays true; the letter that follows is therefore claimed in T and
  // the engine, now off, forwards it with `context_was_active` false. That is R44's own fact —
  // a key T claimed and the engine handed back — one batch later, so it is delivered the same
  // way, and the condition below adds exactly that case and no other. A silent Host death
  // reaches the same shape — the reconnect's fresh context reports false while the cached mode
  // still says true — so that first key is delivered once here too, and stage4b silentdeath
  // records that as the contract (owner decision 2026-10-30).
  const bool context_turned_off =
      !batch.context_was_active && context_was_active_before == true;
  if (engine_declined && claimed_in_t && (batch.context_was_active || context_turned_off)) {
    if (const auto text = forwarded_character(stimulus)) {
      if (auto key = core_.own(Kind::Effect, true)) {
        decision.frontend.push_back({{BackendOperation::Type::CommitText, *text, {}}, *key});
        (void)core_.propose_effect(*key, state_dependency_);
        decision.forward = false;
        decision.eaten = true;
      }
    }
  }
  // R53 rule 1: cache the activity report only from a batch of key stimuli the Host itself
  // evaluated. A candidate action never sets `context_was_active` — the Host's
  // is_candidate_action branch has no key event to report from — so recording one would read
  // "the engine said nothing" as "the engine is off", and rule 1 would then refuse every
  // letter after a single mouse selection. A batch the transport never delivered is not a
  // report either: that would turn a link failure into "the input method is off". A rejected
  // batch returned above and records nothing.
  if (is_key_stimulus(stimulus.type)) {
    const LinkStatus link = real_backend_->link_status();
    if (link.state == LinkState::Established) {
      last_key_active_ = batch.context_was_active;
      cached_mode_ = CachedMode{batch.admission.value_or(batch.context_was_active),
                                link.host_incarnation, link.connection_generation};
    }
  }
  // R76: publish this dispatch's indicator mode sample only for the exact
  // matching session/binding/stimulus/Host/link identity; never from a rejected,
  // transport-generated or stale batch. Independent of `cached_mode_` above.
  record_send_mode_sample(batch, stimulus, indicator_link_before, indicator_session_before,
                          indicator_epoch_before);
  if (decision.frontend.empty()) {
    if (!decision.forward) {
      // Consumed without a document callback still receives an explicit terminal.
      auto key = core_.own(Kind::State, true);
      if (key)
        (void)host_.reject(*key); // explicit no-document-effect terminal
    }
    decision.route =
        decision.forward ? SemanticDecision::Route::Pass : SemanticDecision::Route::State;
    return;
  }
  const auto &first = decision.frontend.front();
  decision.key = first.key;
  decision.text = first.operation.text;
  decision.route = first.operation.type == BackendOperation::Type::CommitText
                       ? SemanticDecision::Route::Effect
                       : SemanticDecision::Route::State;
  decision.intent =
      decision.route == SemanticDecision::Route::Effect ? Intent::Commit : Intent::Preedit;
}

Result SemanticController::propose_effect(Key key) {
  if (real_backend_) {
    for (const auto &record : core_.records())
      if (record.key == key && record.kind == Kind::Effect && record.proposed &&
          record.terminal == Terminal::Pending)
        return Result::Accepted; // already proposed with its preceding STATE dependency
    return Result::Invalid;
  }
  return core_.propose_effect(key, state_dependency_);
}

std::optional<Ticket> SemanticController::open_effect(Key key) { return host_.open(key); }

Result SemanticController::settle_effect(Ticket ticket, EditResult observed) {
  Result result = host_.settle(ticket, observed);
  if (result != Result::Accepted) {
    return result;
  }
  // Drop the fallback-queue entry once the effect reaches a real terminal
  // (Applied / Indeterminate). A known no-mutation refusal keeps it queued:
  // Core released the ticket and the effect stays unresolved.
  const Record *record = nullptr;
  for (const auto &r : core_.records()) {
    if (r.key == ticket.key) {
      record = &r;
      break;
    }
  }
  if (record && record->terminal != Terminal::Pending) {
    pending_.erase(
        std::remove_if(pending_.begin(), pending_.end(),
                       [key = ticket.key](const PendingWork &work) { return work.key == key; }),
        pending_.end());
  }
  if (!real_backend_ && record && record->terminal == Terminal::Applied) {
    note_composition_reset();
  }
  return result;
}

Result SemanticController::settle_state(Key key, EditResult observed) {
  return host_.preedit(key, observed);
}

Pass SemanticController::pass_probe() const { return host_.pass_barrier(); }

bool SemanticController::engine_has_composition_work() const {
  if (!real_backend_)
    return true; // the Mock Backend keeps the shell's previous routing
  return !buffer_.empty() || page_present_;
}

bool SemanticController::cached_mode_is_current() const {
  // No real backend means no engine state was ever reported, and no cache to trust.
  if (real_backend_ == nullptr || !cached_mode_.active)
    return false;
  const LinkStatus link = real_backend_->link_status();
  return link.host_incarnation == cached_mode_.host_incarnation &&
         link.connection_generation == cached_mode_.connection_generation;
}

void SemanticController::invalidate_mode_sample() {
  mode_sample_.reset();
  ++mode_epoch_;
}

void SemanticController::record_bind_mode_sample(std::uint8_t mode, const LinkStatus &link) {
  if (link.state != LinkState::Established)
    return;
  ModeSample sample;
  sample.mode = mode;
  sample.backend_session_id = real_backend_->session_id();
  sample.binding = core_.binding();
  sample.stimulus_id = 0;
  sample.host_incarnation = link.host_incarnation;
  sample.connection_generation = link.connection_generation;
  mode_sample_ = sample;
  ++mode_epoch_;
  indicator_refusal_observed_ = false;
}

void SemanticController::record_send_mode_sample(const BackendBatch &batch,
                                                 const BackendStimulus &stimulus,
                                                 const LinkStatus &link_before,
                                                 std::uint64_t session_before,
                                                 std::uint64_t epoch_before) {
  // Never from a refused/rejected batch or a pre-write synthetic transport forward.
  if (batch.transport_generated || batch.disposition == BackendBatch::Disposition::Reject)
    return;
  // Re-entry fence: any reset, rebind, context replacement, teardown or link fence
  // on this controller during send invalidates the in-flight reply's sample.
  if (mode_epoch_ != epoch_before)
    return;
  if (batch.binding != stimulus.binding || batch.binding != core_.binding() ||
      batch.stimulus_id != stimulus.stimulus_id || stimulus.stimulus_id == 0 ||
      batch.backend_session_id != session_before)
    return;
  const LinkStatus link = real_backend_->link_status();
  if (link.state != LinkState::Established || link_before.state != LinkState::Established)
    return;
  if (real_backend_->session_id() != batch.backend_session_id)
    return;
  if (incarnation_tracked(link) &&
      (link.host_incarnation != link_before.host_incarnation ||
       link.connection_generation != link_before.connection_generation ||
       link.host_incarnation != bound_incarnation_ ||
       link.connection_generation != bound_connection_))
    return;
  if (mode_sample_ && mode_sample_->binding == batch.binding &&
      mode_sample_->stimulus_id > 0 && batch.stimulus_id < mode_sample_->stimulus_id)
    return; // never let an older stimulus overwrite a newer observation
  ModeSample sample;
  sample.mode = static_cast<std::uint8_t>(batch.mode & input_mode_bits_mask);
  sample.backend_session_id = batch.backend_session_id;
  sample.binding = batch.binding;
  sample.stimulus_id = batch.stimulus_id;
  sample.host_incarnation = link.host_incarnation;
  sample.connection_generation = link.connection_generation;
  mode_sample_ = sample;
  indicator_refusal_observed_ = false;
}

SemanticController::IndicatorModeView SemanticController::indicator_mode_view() {
  if (!real_backend_)
    return IndicatorModeView{true, std::nullopt};
  // Pure local reads: link_status() and healthy() touch atomics only, session_id()
  // reads the cached handshake value. Nothing here dials, binds or probes the Host.
  const LinkStatus link = link_status();
  if (link.state != LinkState::Established) {
    // Observed link invalidation discards the sample; 英 stays until a new bind.
    if (mode_sample_)
      invalidate_mode_sample();
    indicator_refusal_observed_ = true;
  }
  const bool established = link.state == LinkState::Established && backend_ready_ &&
                           !indicator_refusal_observed_ && real_backend_->healthy();
  std::optional<std::uint8_t> mode;
  if (established && mode_sample_) {
    const ModeSample &s = *mode_sample_;
    const bool session_ok = s.backend_session_id == real_backend_->session_id();
    const bool link_ok =
        !incarnation_tracked(link) ||
        (s.host_incarnation == link.host_incarnation &&
         s.connection_generation == link.connection_generation &&
         s.host_incarnation == bound_incarnation_ &&
         s.connection_generation == bound_connection_);
    if (s.binding == core_.binding() && session_ok && link_ok)
      mode = s.mode;
  }
  return IndicatorModeView{established, mode};
}

bool SemanticController::engine_has_work_for(const KeyAction &action) const {
  // A lone Shift may be one of the engine's own modifier-only bindings
  // (Hotkey/AltTriggerKeys), which it settles from the press/release pair with nothing
  // composing. Admitting it here is what lets the press reach the engine at all: an
  // application that consults T skips K after a FALSE, so the engine would never record
  // the press the release then settles. Whether the press actually toggles stays
  // Fcitx's decision, taken from its configuration; this shell keeps no state for it.
  if (action.keysym == kKeysymShiftL || action.keysym == kKeysymShiftR)
    return true;
  // R71: leave idle navigation to the application. An aux-only panel is still work
  // (for example, Escape can dismiss a QuickPhrase prompt).
  for (const auto &key : kIdleNavigationKeys) {
    if (action.keysym == key.keysym)
      return engine_has_composition_work();
  }
  // R53 rule 1 is taken from chewing's OnTestKeyDown (windows-chewing-tsf,
  // crates/chewing_tip_host/src/text_service/chewing.rs, on_test_keydown).
  // In Fusion, context_was_active means this context has been active at some point.
  // After toggling an active context off, the character pass-through path supplies a
  // false report on the first character in the off state. Until then, character-less
  // keys keep the historical report and use their composition/panel gates (R71).
  // An unreported context keeps its admission, and a report belongs to its Host and link.
  //
  // It is also only used while that link is **up**. `drop_link()` deliberately keeps the
  // incarnation and the generation, so the identity alone cannot tell a live link from a
  // disconnected one — and rule 1 refuses in T, where K never runs, so a context that kept
  // refusing could never start the reconnect by typing (Codex P2 on 46191e7). A link that is
  // down or reconnecting reads as unknown: the next key goes through K and reconnects.
  if (real_backend_ != nullptr && real_backend_->link_status().state == LinkState::Established &&
      cached_mode_is_current() && cached_mode_.active == false)
    return false;
  // A digit is engine work only while the engine will select a candidate with it. Measured
  // on the pinned pinyin engine (stage3c): with no candidate page it answers a digit with
  // ForwardKey — there is nothing to select — while a page on screen makes the same key
  // select, on the top row and on the keypad alike. Claiming a key the engine only hands
  // back loses it in an application that honours OnTestKeyDown alone, which is the shape
  // R36 and R37 fixed for Return and the editing keys.
  if (is_candidate_digit(action))
    return digit_selects_a_candidate(action);
  // R53 rule 2 follows chewing's OnTestKeyDown (windows-chewing-tsf, on_test_keydown).
  // With nothing composing, the pinned
  // engine answers every key in idle_forwarded_noncharacter with ForwardKey under its default
  // configuration, so a claim here is a claim the engine hands back — and Explorer, which
  // honours T alone, then never renames or refreshes (R53). While something *is* composing
  // these keys keep today's answer, because the composition may have bound one of them.
  if (idle_forwarded_noncharacter(action) && !engine_has_composition_work())
    return false;
  // R36/R37: the editing keys still need composition work. Other keys keep their
  // existing admission.
  if (!editing_key_needs_composition(action))
    return true;
  return engine_has_composition_work();
}

// Overwrite, never accumulate. A repeated T, or K forwarding the same
// application-owned press, yields exactly the same fact.
void SemanticController::application_handled(const KeyAction &action) {
  if (!action.release && !modifier_identity(action.virtual_key, 0, false))
    preceding_ = !action.modified && is_candidate_digit(action) ? ApplicationInput::Digit
                                                               : ApplicationInput::Other;
}

bool SemanticController::is_candidate_digit(const KeyAction &action) {
  // The translated keysym, not the virtual key: the top row and the keypad both carry a
  // digit keysym, while Shift+1/9/0 carry '!' '(' ')' — punctuation the engine handles like
  // any other character, so the gate must not reach it.
  return action.keysym >= '0' && action.keysym <= '9';
}

bool SemanticController::digit_selects_a_candidate(const KeyAction &action) const {
  // The page, not the composition, is the oracle: a number key means "the candidate with
  // this number", so it is engine work exactly while the page holds a candidate to select.
  // A panel carrying only text rows (aux/panel preedit) has no candidate slot, and the
  // engine forwards a digit for it like it does with no page at all. Which index the engine
  // acts on, and what it does with a number past the last entry, stays the engine's own
  // decision — measured: it consumes such a digit rather than forwarding it.
  (void)action;
  if (!page_present_ || !displayed_page_)
    return false;
  for (const auto &entry : displayed_page_->entries)
    if (!entry.placeholder)
      return true;
  return false;
}

bool SemanticController::editing_key_needs_composition(const KeyAction &action) {
  // The keys the pinned pinyin engine handles only inside its non-empty-input branch
  // (stage3c measures the idle and composing behaviour of each one): with nothing
  // composing it can only forward them. Return belongs here through R36, whose idle case
  // is the same claim-then-hand-back shape.
  switch (action.keysym) {
  case kKeysymBackSpace:
  case kKeysymDelete:
  case kKeysymUp:
  case kKeysymDown:
  case kKeysymLeft:
  case kKeysymRight:
  case kKeysymHome:
  case kKeysymEnd:
  case kKeysymReturn:
    return true;
  default:
    return false;
  }
}

bool SemanticController::idle_forwarded_noncharacter(const KeyAction &action) {
  // A non-character key means one the shell classifies as carrying no composition text. The
  // classification is the guard here rather than the virtual key alone, because a character key
  // is engine text whatever its virtual key says; the virtual key then names the key classes
  // below, which is how the rule stays legible against winuser.h.
  if (action.type != KeyAction::Type::Pass)
    return false;
  // The virtual key, not the keysym: the function row is the only one of these the shell
  // translates into a keysym at all, and a rule about which keys the *engine* owns is stated
  // most honestly over the key the user physically pressed.
  const std::uint32_t vk = action.virtual_key;
  if (vk >= kVkF1 && vk <= kVkF24)
    return true;
  if (vk >= kVkBrowserBack && vk <= kVkLaunchApp2)
    return true; // browser, volume, media and launch keys
  switch (vk) {
  case kVkPause:
  case kVkSnapshot:
  case kVkApps:
  case kVkScroll:
    return true;
  default:
    return false;
  }
}

std::optional<PendingWork> SemanticController::drain_work() {
  for (const auto &work : pending_) {
    if (real_backend_ || work.kind == Kind::Effect) {
      return work;
    }
  }
  return std::nullopt;
}

bool SemanticController::finish_pass() {
  // The caller drained (or the probe was Clear): verify honestly before pass.
  return host_.pass_barrier() == Pass::Clear;
}

Key SemanticController::cancel_pass_recovery() {
  // §7.3: the current key gets an explicit CANCELLED terminal; it is eaten and
  // never reported as genuine PASS. The shell reserves capacity for it, even
  // while uncertainty correctly disables normal semantic admission.
  auto owned = core_.record_cancelled_recovery();
  if (!owned) {
    return Key{};
  }
  Key key = *owned;
  return key;
}

void SemanticController::enqueue_state(Key key, std::string text,
                                       std::optional<FormattedPreedit> preedit) {
  const bool live =
      std::any_of(core_.records().begin(), core_.records().end(), [&](const Record &record) {
        return record.key == key && record.key.binding == core_.binding() &&
               record.terminal == Terminal::Pending && !record.uncertain;
      });
  if (!live)
    return;
  if (std::any_of(pending_.begin(), pending_.end(),
                  [&](const PendingWork &w) { return w.key == key; }))
    return;
  pending_.push_back(PendingWork{Kind::State, key, std::move(text), std::move(preedit)});
}

void SemanticController::enqueue_effect(Key key, std::string text,
                                        std::optional<std::uint32_t> cursor, std::string pass_over,
                                        bool motion) {
  const bool live =
      std::any_of(core_.records().begin(), core_.records().end(), [&](const Record &record) {
        return record.key == key && record.key.binding == core_.binding() &&
               record.terminal == Terminal::Pending && !record.uncertain;
      });
  if (!live)
    return;
  if (std::any_of(pending_.begin(), pending_.end(),
                  [&](const PendingWork &w) { return w.key == key; }))
    return;
  pending_.push_back(
      PendingWork{Kind::Effect, key, std::move(text), {}, cursor, std::move(pass_over), motion});
}

void SemanticController::settle_queued_states(EditResult observed) {
  // FIFO, stopping at the first state that cannot settle yet: a blocked state
  // means an earlier record is still pending/uncertain, and order must hold.
  while (!pending_.empty() && pending_.front().kind == Kind::State) {
    const Key key = pending_.front().key;
    const Result result = settle_state(key, observed);
    if (result == Result::Accepted) {
      pending_.erase(pending_.begin());
    } else if (result == Result::Blocked) {
      return;
    } else {
      // Stale (context fenced — record already settled by Core) or Duplicate
      // (already settled): the queue entry no longer represents live work.
      pending_.erase(pending_.begin());
    }
  }
}

Result SemanticController::settle_front_state(Key key, EditResult observed) {
  const Result result = settle_state(key, observed);
  if (result == Result::Accepted)
    pending_.erase(std::remove_if(pending_.begin(), pending_.end(),
                                  [&](const PendingWork &work) { return work.key == key; }),
                   pending_.end());
  return result;
}

Result SemanticController::reject_unadmitted(Key key) {
  const Result result = core_.reject(key);
  if (result == Result::Accepted && state_dependency_ == key.sequence)
    state_dependency_ = core_.consumed_state();
  return result;
}

void SemanticController::discard_settled_work() {
  std::erase_if(pending_, [&](const PendingWork &work) {
    for (const auto &record : core_.records()) {
      if (record.key == work.key)
        return record.terminal != Terminal::Pending && !record.uncertain;
    }
    return false;
  });
}

bool SemanticController::state_applicable(Key key) const {
  if (key.binding != core_.binding() || key.sequence <= core_.consumed_state())
    return false;
  bool found = false;
  for (const auto &record : core_.records()) {
    if (record.key == key) {
      found =
          record.kind == Kind::State && record.terminal == Terminal::Pending && !record.uncertain;
    }
    if (record.key.binding == key.binding && record.key.sequence < key.sequence &&
        (record.terminal == Terminal::Pending || record.uncertain))
      return false;
  }
  return found;
}

void SemanticController::retire_terminals() {
  std::vector<Key> retired;
  for (const auto &record : core_.records()) {
    const bool queued = std::any_of(pending_.begin(), pending_.end(), [&](const PendingWork &work) {
      return work.key == record.key;
    });
    if (record.terminal != Terminal::Pending && !record.uncertain && !queued) {
      retired.push_back(record.key);
    }
  }
  for (const Key &key : retired) {
    (void)core_.acknowledge(key);
  }
}

ResetFlush SemanticController::flush_backend_reset(ResetSource source) {
  // One door for the intent `note_composition_terminated()` arms. The answer is the flag, not
  // the caller's memory of why it came: whoever gets here first runs the reset and clears it,
  // and every later arrival — a deferred wake-up, a boundary that flushed on the way out, the
  // next key — sees an empty intent and does nothing. That is what makes the deferral safe to
  // duplicate, and why a context that has already moved on needs no cancelling.
  // Eviction is the final owner of the binding and always resets before unbinding.
  if (!real_backend_ || (!backend_reset_pending_ && source != ResetSource::Evict))
    return {};
  // The same call the key path makes, and the same treatment of its answer: a reset the Host
  // refused ends this context's readiness, and the next dispatch re-establishes it through
  // `ensure_semantic_ready`. Not retried here, because the link-loss case that would need a
  // retry destroys the Host contexts anyway (the disconnect unbinds every one of them, and a
  // rebind creates a fresh input context), so a retry could only block the thread again.
  const bool ok = real_backend_->reset(core_.binding());
  backend_ready_ = ok;
  // R76: a Host reset discards the observed engine mode until another sample.
  invalidate_mode_sample();
  indicator_refusal_observed_ = !ok;
  backend_reset_pending_ = false;
  return ResetFlush{true, ok};
}

void SemanticController::note_composition_reset() {
  buffer_.clear();
  state_dependency_ = 0;
}

void SemanticController::note_composition_terminated() {
  if (real_backend_)
    backend_reset_pending_ = true; // defer Host work until outside EditSession
  buffer_.clear();
  state_dependency_ = 0;
  // External termination removed the composition the candidates belonged to; the
  // projected page is no longer current and must not be shown or acted on.
  clear_displayed_page();
  // External termination is an authority event: queued work reaches explicit
  // terminals (cancel), never a silent drop.
  std::vector<PendingWork> queued = std::move(pending_);
  pending_.clear();
  for (const auto &work : queued) {
    (void)host_.cancel(work.key);
  }
  for (const auto &record : core_.records()) {
    if (record.terminal == Terminal::Pending) {
      (void)host_.cancel(record.key);
    }
  }
}

Result SemanticController::replace_context(std::uint64_t context_id) {
  const Binding previous = core_.binding();
  const std::uint64_t next_lifetime = lifetime_ + 1;
  Result result = core_.replace_context(Binding{context_id, next_lifetime, 1});
  if (result == Result::Accepted) {
    // Replacement fences readiness; a fresh binding must rebind explicitly.
    (void)core_.rebind();
    invalidate_mode_sample();
    if (real_backend_) {
      real_backend_->unbind(previous);
      std::uint8_t rebind_mode = 0;
      backend_ready_ = real_backend_->bind_with_mode(core_.binding(), rebind_mode);
      // The new binding belongs to the current link identity.
      const LinkStatus link = real_backend_->link_status();
      bound_incarnation_ = backend_ready_ ? link.host_incarnation : 0;
      bound_connection_ = backend_ready_ ? link.connection_generation : 0;
      if (backend_ready_)
        record_bind_mode_sample(rebind_mode, link);
      indicator_refusal_observed_ = !backend_ready_;
    }
    lifetime_ = next_lifetime;
    id_ = context_id;
    state_dependency_ = 0;
    buffer_.clear();
    pending_.clear();
    clear_displayed_page();
  }
  return result;
}

void SemanticController::destroy() {
  invalidate_mode_sample();
  indicator_refusal_observed_ = true;
  if (real_backend_) {
    real_backend_->unbind(core_.binding());
    backend_ready_ = false;
    bound_incarnation_ = 0;
    bound_connection_ = 0;
  }
  core_.destroy_context();
  buffer_.clear();
  pending_.clear();
  clear_displayed_page();
}

} // namespace fusion::tsf
