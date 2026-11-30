#include "tsf/service.hpp"

#include "fusion/build_identity.hpp"
#include "tsf/anchor_probe.hpp"
#include "tsf/candidate_presentation.hpp"
#include "tsf/diag.hpp"
#include "tsf/key_pairing.hpp"
#include "tsf/observation.hpp"

#ifdef FUSION_WITH_FCITX5
#include "ipc/ipc_backend.hpp"
#endif

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cwchar>
#include <optional>

namespace fusion::tsf {

namespace {

// InputScope.h declares these GUIDs as link-time symbols, but the desktop SDK
// does not ship a separate msctf import library in all supported toolchains.
// Keep the documented values local to the probe instead of changing the link
// surface of the TIP.
constexpr GUID kIidTfInputScope{
    0xfde1eaee, 0x6924, 0x4cdf, {0x91, 0xe7, 0xda, 0x38, 0xcf, 0xf5, 0x55, 0x9d}};
constexpr GUID kGuidPropInputScope{
    0x1713dd5a, 0x68e7, 0x4a5b, {0x9a, 0xf6, 0x59, 0x2a, 0x59, 0x5c, 0x77, 0x8d}};

// R51: the class of the message-only window that carries a deferred Host reset to this thread's
// message loop. Process-unique and registered with the executable's instance, like the candidate
// window classes, so a TIP unload cannot leave a class pointing at unloaded code.
constexpr const wchar_t kDeferredResetClassName[] = L"FusionTsfDeferredReset";

bool move_caret(ITfContext *context, ITfRange *range, TfEditCookie ec) {
  ComRef<ITfRange> caret;
  if (FAILED(range->Clone(caret.out())) || FAILED(caret->Collapse(ec, TF_ANCHOR_END))) {
    return false;
  }
  TF_SELECTION selection{};
  selection.range = caret.get();
  selection.style.ase = TF_AE_NONE;
  selection.style.fInterimChar = FALSE;
  return SUCCEEDED(context->SetSelection(ec, 1, &selection));
}

std::wstring widen(const std::string &text) {
  if (text.empty())
    return {};
  const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                        static_cast<int>(text.size()), nullptr, 0);
  if (count <= 0)
    return {};
  std::wstring result(static_cast<std::size_t>(count), L'\0');
  if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
                          result.data(), count) != count)
    return {};
  return result;
}
std::string narrow(const std::wstring &text) {
  if (text.empty())
    return {};
  const int count =
      WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
                          nullptr, 0, nullptr, nullptr);
  if (count <= 0)
    return {};
  std::string result(static_cast<std::size_t>(count), '\0');
  if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
                          result.data(), count, nullptr, nullptr) != count)
    return {};
  return result;
}
// The recovery module formats content-free lines; this is its only output door.
void recovery_log(const char *name, const char *details) { diag::diagf(name, "%s", details); }
// A successful write followed by a different document state is diagnostic only.
// Lengths are counts, never text, so the line stays content-free.
void host_modified(const char *name, std::uint64_t cid, const char *reason, ULONG length,
                   std::size_t want) {
  diag::diagf(name, "cid=%" PRIu64 " reason=%s len=%lu want=%zu", cid, reason, length, want);
}
KeyAction physical_key(WPARAM vk, LPARAM scan) {
  const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
  const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
  const bool win = (GetKeyState(VK_LWIN) & 0x8000) || (GetKeyState(VK_RWIN) & 0x8000);
#ifndef FUSION_WITH_FCITX5
  (void)scan;
  return classify_key(static_cast<std::uint32_t>(vk), ctrl, alt, win);
#else
  BYTE state[256]{};
  wchar_t text[8]{};
  char32_t character = 0;
  if (GetKeyboardState(state)) {
    // Flag 4 leaves the keyboard dead-key state untouched (Windows 10 1607+).
    const int count = ToUnicodeEx(static_cast<UINT>(vk), static_cast<UINT>((scan >> 16) & 0xff),
                                  state, text, 8, 4, GetKeyboardLayout(0));
    if (count == 1 && !(text[0] >= 0xd800 && text[0] <= 0xdfff))
      character = text[0];
    else if (count == 2 && text[0] >= 0xd800 && text[0] <= 0xdbff && text[1] >= 0xdc00 &&
             text[1] <= 0xdfff)
      character = 0x10000u + ((text[0] - 0xd800u) << 10) + text[1] - 0xdc00u;
  }
  return translate_key(static_cast<std::uint32_t>(vk), ctrl, alt, win, character,
                       (state[VK_SHIFT] & 0x80) != 0, (state[VK_CAPITAL] & 1) != 0,
                       static_cast<std::uint32_t>((scan >> 16) & 0xff));
#endif
}
const char *route_name(SemanticDecision::Route route) {
  switch (route) {
  case SemanticDecision::Route::Pass:
    return "Pass";
  case SemanticDecision::Route::State:
    return "State";
  case SemanticDecision::Route::Effect:
    return "Effect";
  case SemanticDecision::Route::Reject:
    return "Reject";
  case SemanticDecision::Route::FailOpen:
    return "FailOpen";
  case SemanticDecision::Route::CancelledRecovery:
    return "CancelledRecovery";
  }
  return "?";
}

// --- development diagnostics for one key event's chain (requirement J) ---

// R52: which modifier a physical event is, read from the same lparam fields the key
// translation uses — the scan code in bits 16-23, the extended flag in bit 24. Null for every
// key that is not a modifier.
const char *modifier_name(WPARAM wparam, LPARAM lparam) {
  const auto raw = static_cast<std::uint32_t>(lparam);
  return modifier_identity(static_cast<std::uint32_t>(wparam), (raw >> 16) & 0xff,
                           (raw & 0x01000000u) != 0);
}

// R53 measurement: the T/K pairing counters, one set per thread. TSF delivers T and K on the
// thread that owns the context, so a per-thread counter is the per-context one.
KeyPairing &key_pairing() {
  thread_local KeyPairing pairing;
  return pairing;
}

// The identity a key may be named by without naming it: its scan code and the message time of
// the event carrying it. Both are already redacted for every key that could carry content, and
// neither is content. An injected key can arrive with message time 0, in which case two presses
// of the same key are indistinguishable — the counters then see a repeat, which is reported as
// such rather than guessed away.
KeyEventId key_event_id(WPARAM wparam, LPARAM lparam) {
  (void)wparam;
  const auto raw = static_cast<std::uint32_t>(lparam);
  return KeyEventId{(raw >> 16) & 0xff, static_cast<std::uint32_t>(GetMessageTime())};
}

// R52: the answer the TIP gave the application for the physical key this dispatch produced.
// `eaten` is ownership, `forward` is the deliberate hand-back, `pass` is no claim at all.
const char *dispatch_result(const SemanticDecision &decision) {
  if (decision.eaten)
    return "eaten";
  if (decision.forward)
    return "forward";
  return "pass";
}

void diag_key_arrival(ITfContext *pic, WPARAM vk, LPARAM lparam, std::uint64_t context_id,
                      std::uint64_t seq) {
  // A modifier's identity is a key position, not content, so it is the one key fact this log
  // may name. Every other key is named by its sequence number alone: the pairing counters join
  // the lines, so the line no longer needs the virtual key — and dropping it is what lets the
  // line carry `seq` at all, because the privacy policy reduces a details string carrying `vk=`
  // to a marker.
  if (const char *mod = modifier_name(vk, lparam)) {
    diag::diagf("KEY_ARRIVAL", "mod=%s down ctx=%p cid=%" PRIu64 " seq=%" PRIu64, mod,
          static_cast<void *>(pic), context_id, seq);
    return;
  }
  diag::diagf("KEY_ARRIVAL", "seq=%" PRIu64 " ctx=%p cid=%" PRIu64, seq, static_cast<void *>(pic),
        context_id);
}

// ---------------------------------------------------------------------------
// Edit sessions. Each captures the service COM identity (AddRef), the context
// entry pointer plus its generation, and revalidates both at grant time, so a
// session granted against a destroyed/replaced context fences itself instead
// of mutating the wrong document (D072 §8).
// ---------------------------------------------------------------------------

class StateEditSession final : public ITfEditSession {
public:
  StateEditSession(TextService &service, ContextEntry &entry, std::uint64_t generation,
                   fusion::Key key, std::wstring text)
      : service_(&service), entry_(&entry), generation_(generation), key_(key),
        text_(std::move(text)) {
    hold_ = service.hold_entry(&entry);
    service.AddRef();
  }
  ~StateEditSession() { service_->Release(); }
  StateEditSession(const StateEditSession &) = delete;
  StateEditSession &operator=(const StateEditSession &) = delete;

  STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
    if (ppv == nullptr) {
      return E_POINTER;
    }
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfEditSession)) {
      *ppv = static_cast<ITfEditSession *>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++ref_count_; }
  STDMETHODIMP_(ULONG) Release() override {
    const ULONG count = --ref_count_;
    if (count == 0) {
      delete this;
    }
    return count;
  }

  STDMETHODIMP DoEditSession(TfEditCookie ec) override {
    ContextEntry *entry = service_->find_entry_alive(entry_, generation_);
    if (entry == nullptr) {
      diag::diagf("FENCE", "kind=state stale-entry key.seq=%" PRIu64, key_.sequence);
      return S_OK;
    }
    if (entry->cleanup.pending()) {
      service_->schedule_cleanup(*entry);
      return S_OK;
    }
    bool mutated = false;
    if (!entry->semantic.state_applicable(key_)) {
      entry->semantic.enqueue_state(key_, narrow(text_));
      service_->schedule_async_pump(*entry);
      return S_OK;
    }
    const fusion::EditResult observed = service_->apply_state_text(*entry, ec, text_, mutated);
    const fusion::Result settled = entry->semantic.settle_state(key_, observed);
    diag::diagf("SETTLE_STATE", "key.seq=%" PRIu64 " observed=%d settled=%d mutated=%d", key_.sequence,
          static_cast<int>(observed), static_cast<int>(settled), mutated ? 1 : 0);
    if (settled == fusion::Result::Blocked) {
      // An earlier record is still unresolved: keep this owned key queued for a
      // later async opportunity (latest-wins projection already applied).
      entry->semantic.enqueue_state(key_, narrow(text_));
      service_->schedule_async_pump(*entry);
    }
    return S_OK;
  }

private:
  std::atomic<ULONG> ref_count_{1};
  std::shared_ptr<ContextEntry> hold_;
  TextService *service_;
  ContextEntry *entry_;
  std::uint64_t generation_;
  fusion::Key key_;
  std::wstring text_;
};

class EffectEditSession final : public ITfEditSession {
public:
  EffectEditSession(TextService &service, ContextEntry &entry, std::uint64_t generation,
                    fusion::Key key, std::wstring text)
      : service_(&service), entry_(&entry), generation_(generation), key_(key),
        text_(std::move(text)) {
    hold_ = service.hold_entry(&entry);
    service.AddRef();
  }
  ~EffectEditSession() { service_->Release(); }
  EffectEditSession(const EffectEditSession &) = delete;
  EffectEditSession &operator=(const EffectEditSession &) = delete;

  STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
    if (ppv == nullptr) {
      return E_POINTER;
    }
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfEditSession)) {
      *ppv = static_cast<ITfEditSession *>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++ref_count_; }
  STDMETHODIMP_(ULONG) Release() override {
    const ULONG count = --ref_count_;
    if (count == 0) {
      delete this;
    }
    return count;
  }

  STDMETHODIMP DoEditSession(TfEditCookie ec) override {
    ContextEntry *entry = service_->find_entry_alive(entry_, generation_);
    if (entry == nullptr) {
      diag::diagf("FENCE", "kind=effect stale-entry key.seq=%" PRIu64, key_.sequence);
      return S_OK;
    }
    if (entry->cleanup.pending()) {
      service_->schedule_cleanup(*entry);
      return S_OK;
    }
    // D072 §8/README: the single execution ticket opens only now — after grant
    // and revalidation, immediately before the real document mutation.
    auto ticket = entry->semantic.open_effect(key_);
    if (!ticket) {
      diag::diagf("EFFECT_OPEN_BLOCKED", "key.seq=%" PRIu64, key_.sequence);
      entry->semantic.enqueue_effect(key_, narrow(text_));
      service_->schedule_async_pump(*entry);
      return S_OK;
    }
    bool mutated = false;
    const fusion::EditResult observed = service_->apply_effect_text(*entry, ec, text_, mutated);
    const fusion::Result settled = entry->semantic.settle_effect(*ticket, observed);
    diag::diagf("SETTLE_EFFECT", "key.seq=%" PRIu64 " observed=%d settled=%d mutated=%d", key_.sequence,
          static_cast<int>(observed), static_cast<int>(settled), mutated ? 1 : 0);
    if (observed == fusion::EditResult::RefusedNoMutation && settled == fusion::Result::Accepted) {
      entry->semantic.enqueue_effect(key_, narrow(text_));
      service_->schedule_async_pump(*entry);
    }
    return S_OK;
  }

private:
  std::atomic<ULONG> ref_count_{1};
  std::shared_ptr<ContextEntry> hold_;
  TextService *service_;
  ContextEntry *entry_;
  std::uint64_t generation_;
  fusion::Key key_;
  std::wstring text_;
};

// A thin execution opportunity for the original ordered frontend callbacks.
// Core retains all causal/terminal accounting; this session adds no ledger.
class FrontendEditSession final : public ITfEditSession {
public:
  FrontendEditSession(TextService &service, ContextEntry &entry)
      : service_(service), hold_(service.hold_entry(&entry)), generation_(entry.generation) {
    service_.AddRef();
  }
  ~FrontendEditSession() { service_.Release(); }
  STDMETHODIMP QueryInterface(REFIID iid, void **out) override {
    if (!out)
      return E_POINTER;
    *out = nullptr;
    if (iid != IID_IUnknown && iid != IID_ITfEditSession)
      return E_NOINTERFACE;
    *out = static_cast<ITfEditSession *>(this);
    AddRef();
    return S_OK;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
  STDMETHODIMP_(ULONG) Release() override {
    const auto refs = --refs_;
    if (!refs)
      delete this;
    return refs;
  }
  STDMETHODIMP DoEditSession(TfEditCookie ec) override {
    auto *entry = service_.find_entry_alive(hold_.get(), generation_);
    if (entry && !entry->cleanup.pending())
      service_.apply_frontend(*entry, ec);
    return S_OK;
  }

private:
  std::atomic<ULONG> refs_{1};
  TextService &service_;
  std::shared_ptr<ContextEntry> hold_;
  std::uint64_t generation_;
};

class CleanupEditSession final : public ITfEditSession {
public:
  CleanupEditSession(TextService &service, ContextEntry &entry, std::uint64_t generation)
      : service_(&service), entry_(&entry), generation_(generation),
        serial_(entry.cleanup.serial()) {
    hold_ = service.hold_entry(&entry);
    identity_ = qi<IUnknown>(entry.composition, IID_IUnknown);
    service.AddRef();
  }
  ~CleanupEditSession() { service_->Release(); }
  CleanupEditSession(const CleanupEditSession &) = delete;
  CleanupEditSession &operator=(const CleanupEditSession &) = delete;

  STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
    if (ppv == nullptr) {
      return E_POINTER;
    }
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfEditSession)) {
      *ppv = static_cast<ITfEditSession *>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++ref_count_; }
  STDMETHODIMP_(ULONG) Release() override {
    const ULONG count = --ref_count_;
    if (count == 0) {
      delete this;
    }
    return count;
  }

  STDMETHODIMP DoEditSession(TfEditCookie ec) override {
    ContextEntry *entry = service_->find_entry_alive(entry_, generation_);
    if (entry == nullptr) {
      diag::diagf("FENCE", "kind=cleanup stale-entry");
      return S_OK;
    }
    const auto current = qi<IUnknown>(entry->composition, IID_IUnknown);
    if (!identity_ || current.get() != identity_.get())
      return S_OK; // never clear a replacement composition
    const auto result = entry->cleanup.execute(serial_, generation_, identity_.get(), [&] {
      if (!service_->clear_composition_text(*entry, ec))
        return false;
      const auto after_clear = qi<IUnknown>(entry->composition, IID_IUnknown);
      if (entry->generation != generation_ ||
          (after_clear && after_clear.get() != identity_.get()) ||
          !service_->end_composition(*entry, ec))
        return false;
      entry->semantic.note_composition_terminated();
      // R51: this cleanup ends the composition from inside a session, which is exactly where a
      // Host call may not run. Arm the reset and let the message loop answer it; without this
      // the entry keeps an intent only a later key would ever flush, and the Host context keeps
      // its preedit for as long as that process lives.
      service_->request_backend_reset(*entry, ResetSource::Terminated);
      return true;
    });
    if (!result)
      return S_OK;
    diag::diagf(*result ? "CLEANUP_DONE" : "CLEANUP_FAILED", "cid=%" PRIu64,
          entry->semantic.context_id());
    return *result ? S_OK : E_FAIL;
  }

private:
  std::atomic<ULONG> ref_count_{1};
  std::shared_ptr<ContextEntry> hold_;
  TextService *service_;
  ContextEntry *entry_;
  std::uint64_t generation_;
  std::uint64_t serial_;
  ComRef<IUnknown> identity_;
};

// Async fallback pump: executes queued work after a refused synchronous
// session. STATE work applies latest-wins text and settles FIFO; EFFECT work
// reopens through the normal propose/open/mutate/settle boundary.
class AsyncPumpSession final : public ITfEditSession {
public:
  AsyncPumpSession(TextService &service, ContextEntry &entry, std::uint64_t generation)
      : service_(&service), entry_(&entry), generation_(generation) {
    hold_ = service.hold_entry(&entry);
    service.AddRef();
  }
  ~AsyncPumpSession() { service_->Release(); }
  AsyncPumpSession(const AsyncPumpSession &) = delete;
  AsyncPumpSession &operator=(const AsyncPumpSession &) = delete;

  STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
    if (ppv == nullptr) {
      return E_POINTER;
    }
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfEditSession)) {
      *ppv = static_cast<ITfEditSession *>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++ref_count_; }
  STDMETHODIMP_(ULONG) Release() override {
    const ULONG count = --ref_count_;
    if (count == 0) {
      delete this;
    }
    return count;
  }

  STDMETHODIMP DoEditSession(TfEditCookie ec) override {
    ContextEntry *entry = service_->find_entry_alive(entry_, generation_);
    if (entry == nullptr) {
      diag::diagf("FENCE", "kind=async-pump stale-entry");
      return S_OK;
    }
    if (entry->cleanup.pending()) {
      service_->note_async_done(*entry, false);
      service_->schedule_cleanup(*entry);
      return S_OK;
    }
    if (entry->semantic.real_frontend()) {
      const std::size_t applied = service_->apply_frontend(*entry, ec);
      if (applied != 0)
        key_pairing().on_async_effects(applied); // document writes in an async edit session
      service_->note_async_done(*entry, applied != 0);
      return S_OK;
    }
    const auto &pending = entry->semantic.pending();
    const std::size_t before = pending.size();
    if (!pending.empty() && pending.front().kind == fusion::Kind::State &&
        entry->semantic.state_applicable(pending.front().key)) {
      std::wstring latest;
      for (const auto &work : pending) {
        if (work.kind != fusion::Kind::State)
          break;
        latest = widen(work.text);
      }
      bool mutated = false;
      const fusion::EditResult observed = service_->apply_state_text(*entry, ec, latest, mutated);
      entry->semantic.settle_queued_states(observed);
      diag::diagf("PUMP_STATE", "observed=%d queue=%zu", static_cast<int>(observed),
            entry->semantic.pending().size());
    } else if (!pending.empty() && pending.front().kind == fusion::Kind::Effect) {
      const PendingWork work = pending.front();
      auto ticket = entry->semantic.open_effect(work.key);
      if (ticket) {
        bool mutated = false;
        const fusion::EditResult observed =
            service_->apply_effect_text(*entry, ec, widen(work.text), mutated);
        const fusion::Result settled = entry->semantic.settle_effect(*ticket, observed);
        diag::diagf("PUMP_EFFECT", "key.seq=%" PRIu64 " observed=%d settled=%d", work.key.sequence,
              static_cast<int>(observed), static_cast<int>(settled));
      } else {
        diag::diagf("PUMP_EFFECT_OPEN_BLOCKED", "key.seq=%" PRIu64, work.key.sequence);
      }
    }
    service_->note_async_done(*entry, entry->semantic.pending().size() < before);
    return S_OK;
  }

private:
  std::atomic<ULONG> ref_count_{1};
  std::shared_ptr<ContextEntry> hold_;
  TextService *service_;
  ContextEntry *entry_;
  std::uint64_t generation_;
};

// Read-only caret probe for the Stage 5 candidate surface. It resolves the live
// composition range (or the default selection when no composition exists yet)
// through the context's active view (ITfContext::GetActiveView) and records the
// screen-space anchor on the entry. The popup itself is positioned outside the
// session, where UI calls belong.
//
// The same function answers both paths that need an anchor: a key dispatch, and a layout
// notification for a page that is already on screen (R46). `trigger` only decides how the
// successful probe is reported; the calls, their order and their failure codes are
// identical, so the two cannot drift apart.
void probe_anchor(ContextEntry &entry, TfEditCookie ec, ProbeTrigger trigger) {
  entry.candidate_anchor_valid = false;
  // The authoritative live view is the context's active view: ITfContext is not
  // queried for ITfContextView, it hands one out through GetActiveView. A
  // failing HRESULT, a null view or no active view is a presentation failure
  // only: the anchor stays invalid, the caller hides the page, and no engine
  // semantic event is invented.
  //
  // R25: the popup is invisible in Firefox's contenteditable editor while it works
  // in that browser's address bar and search field, so the anchor query is the
  // suspect and it used to fail silently. These lines are content-free (stage,
  // HRESULT, screen geometry) and appear only under FUSION_TSF_DIAGNOSTICS.
  ComRef<ITfContextView> view;
  const HRESULT view_hr = entry.context->GetActiveView(view.out());
  // R49: the window the popup is owned by. The context's view reports the application
  // window its text is in; with no view, or a view that reports no window, the thread focus
  // is the window this UI thread is typing into. Resolved on every probe, including a probe
  // that then fails: ownership is a fact about the context, not about the rectangle. It is
  // stored per entry, so a popup whose owner changed or died is recreated rather than left
  // under a window it no longer belongs to.
  HWND owner = nullptr;
  bool owner_from_view = false;
  if (SUCCEEDED(view_hr) && view) {
    HWND view_window = nullptr;
    if (SUCCEEDED(view->GetWnd(&view_window)) && view_window != nullptr) {
      owner = view_window;
      owner_from_view = true;
    }
  }
  if (owner == nullptr)
    owner = GetFocus();
  entry.candidate_owner = owner;
  entry.candidate_owner_from_view = owner_from_view;
  if (FAILED(view_hr) || !view) {
    diag::diagf("ANCHOR_PROBE", "stage=no-active-view hr=0x%08lX", static_cast<unsigned long>(view_hr));
    return;
  }
  ComRef<ITfRange> range;
  bool from_composition = false;
  if (entry.composition != nullptr && SUCCEEDED(entry.composition->GetRange(range.out())) &&
      range) {
    // Composition range is the caret while preedit text is present.
    from_composition = true;
  } else {
    TF_SELECTION selection{};
    ULONG fetched = 0;
    const HRESULT selection_hr =
        entry.context->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &selection, &fetched);
    if (FAILED(selection_hr) || fetched == 0 || selection.range == nullptr) {
      diag::diagf("ANCHOR_PROBE", "stage=no-range source=selection hr=0x%08lX fetched=%lu",
            static_cast<unsigned long>(selection_hr), static_cast<unsigned long>(fetched));
      return;
    }
    range = ComRef<ITfRange>(selection.range); // takes over the GetSelection reference
  }
  RECT rect{};
  BOOL clipped = FALSE;
  const char *source = from_composition ? "composition" : "selection";
  HRESULT hr = view->GetTextExt(ec, range.get(), &rect, &clipped);
  if (FAILED(hr) && from_composition) {
    // R25 (measured 2026-10-20 in a local fixture): Firefox answers GetTextExt with
    // TS_E_NOLAYOUT for the composition range on every keystroke, so the popup stayed
    // hidden for the whole session while composition and commit worked. The same view
    // answers the selection (caret) range with a valid rectangle from the second
    // keystroke on, so fall back to the caret instead of hiding the page. A collapsed
    // clone of the composition range fails the same way and is deliberately not tried.
    TF_SELECTION caret{};
    ULONG fetched = 0;
    const HRESULT selection_hr =
        entry.context->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &caret, &fetched);
    if (SUCCEEDED(selection_hr) && fetched > 0 && caret.range != nullptr) {
      ComRef<ITfRange> caret_range(caret.range); // takes over the GetSelection reference
      RECT caret_rect{};
      BOOL caret_clipped = FALSE;
      const HRESULT caret_hr = view->GetTextExt(ec, caret_range.get(), &caret_rect, &caret_clipped);
      if (SUCCEEDED(caret_hr)) {
        rect = caret_rect;
        clipped = caret_clipped;
        hr = caret_hr;
        source = "composition-caret";
      }
    }
  }
  AnchorObservation obs;
  obs.hr = hr;
  obs.clipped = clipped;
  obs.source = source;
  if (SUCCEEDED(hr)) {
    obs.has_rect = true;
    obs.rect = rect;
  }
  const LastGoodAnchor last_good{entry.candidate_anchor_last, entry.candidate_anchor_last_valid};
  const AnchorDecision decision = decide_anchor(obs, last_good, trigger);
  if (!decision.placed) {
    // A probe with no anchor to keep: the page defers, and this is the line the R46 report
    // is read from (`stage=text-ext … hr=0x80040206`).
    diag::diagf("ANCHOR_PROBE", "stage=text-ext source=%s hr=0x%08lX", source,
          static_cast<unsigned long>(hr));
    return;
  }
  entry.candidate_anchor = decision.anchor;
  entry.candidate_anchor_valid = true;
  if (decision.becomes_last_good) {
    entry.candidate_anchor_last = decision.anchor;
    entry.candidate_anchor_last_valid = true;
  }
  if (decision.retained) {
    // R46: there was no layout for this range right now, and the page stays at the place
    // this context's text last had one. The failing code is kept in the line so the two
    // cases — no layout yet, and no probe that ever succeeded — are told apart.
    diag::diagf("ANCHOR_PROBE", "stage=ok source=%s hr=0x%08lX anchor=%ld,%ld", decision.source,
          static_cast<unsigned long>(hr), decision.anchor.x, decision.anchor.y);
    return;
  }
  if (decision.range != nullptr) {
    // R46: a layout notification's re-probe resolved a rectangle. `source` says which path
    // produced it, `range` says which range it was measured on.
    diag::diagf("ANCHOR_PROBE", "stage=ok source=%s range=%s rect=%ld,%ld,%ld,%ld clipped=%d",
          decision.source, decision.range, rect.left, rect.top, rect.right, rect.bottom,
          clipped != FALSE ? 1 : 0);
    return;
  }
  diag::diagf("ANCHOR_PROBE", "stage=ok source=%s rect=%ld,%ld,%ld,%ld clipped=%d", decision.source,
        rect.left, rect.top, rect.right, rect.bottom, clipped != FALSE ? 1 : 0);
}

class AnchorProbeSession final : public ITfEditSession {
public:
  AnchorProbeSession(TextService &service, ContextEntry &entry)
      : service_(&service), entry_(&entry), generation_(entry.generation) {
    hold_ = service.hold_entry(&entry);
    service.AddRef();
  }
  ~AnchorProbeSession() { service_->Release(); }
  AnchorProbeSession(const AnchorProbeSession &) = delete;
  AnchorProbeSession &operator=(const AnchorProbeSession &) = delete;

  STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
    if (ppv == nullptr)
      return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfEditSession)) {
      *ppv = static_cast<ITfEditSession *>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++ref_count_; }
  STDMETHODIMP_(ULONG) Release() override {
    const ULONG count = --ref_count_;
    if (count == 0)
      delete this;
    return count;
  }

  STDMETHODIMP DoEditSession(TfEditCookie ec) override {
    ContextEntry *entry = service_->find_entry_alive(entry_, generation_);
    if (entry == nullptr)
      return S_OK;
    probe_anchor(*entry, ec, ProbeTrigger::Key);
    return S_OK;
  }

private:
  std::atomic<ULONG> ref_count_{1};
  std::shared_ptr<ContextEntry> hold_;
  TextService *service_;
  ContextEntry *entry_;
  std::uint64_t generation_;
};

// R46: the re-probe a layout notification asks for. It is read-only, so it cannot touch the
// application's text even by accident, and asynchronous, because the notification can arrive
// while this thread is inside another context's edit. What it does *not* do is move the
// window: a placement is a UI call, so the session posts the popup its own reposition
// message and the message loop runs the move after the session has returned.
class LayoutReprobeSession final : public ITfEditSession {
public:
  LayoutReprobeSession(TextService &service, ContextEntry &entry)
      : service_(&service), entry_(&entry), generation_(entry.generation) {
    hold_ = service.hold_entry(&entry);
    service.AddRef();
  }
  ~LayoutReprobeSession() { service_->Release(); }
  LayoutReprobeSession(const LayoutReprobeSession &) = delete;
  LayoutReprobeSession &operator=(const LayoutReprobeSession &) = delete;

  STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
    if (ppv == nullptr)
      return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfEditSession)) {
      *ppv = static_cast<ITfEditSession *>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++ref_count_; }
  STDMETHODIMP_(ULONG) Release() override {
    const ULONG count = --ref_count_;
    if (count == 0)
      delete this;
    return count;
  }

  STDMETHODIMP DoEditSession(TfEditCookie ec) override {
    ContextEntry *entry = service_->find_entry_alive(entry_, generation_);
    if (entry == nullptr)
      return S_OK;
    entry->layout_reprobe_pending = false;
    probe_anchor(*entry, ec, ProbeTrigger::LayoutChange);
    // The same question the delivered reposition asks, asked here: a page hidden while this
    // session was queued has no reason to be posted a re-show for. Posting it anyway would
    // leave the two decisions one message apart, and the message is the part that could
    // disagree.
    if (entry->candidate_anchor_valid && entry->candidates &&
        popup_may_be_placed(entry->candidates->visible(), entry->candidate_page_deferred))
      entry->candidates->request_reposition();
    return S_OK;
  }

private:
  std::atomic<ULONG> ref_count_{1};
  std::shared_ptr<ContextEntry> hold_;
  TextService *service_;
  ContextEntry *entry_;
  std::uint64_t generation_;
};

// R46: the sink TSF calls when a context's text layout changes. It carries the entry's
// identity and generation instead of a reference, so a notification that arrives after the
// context is gone runs into the same fence every other late callback uses. One per live
// entry, advised through ITfSource on the context.
class LayoutSink final : public ITfTextLayoutSink {
public:
  LayoutSink(TextService &service, ContextEntry &entry)
      : service_(&service), entry_(&entry), generation_(entry.generation) {
    service.AddRef();
  }
  ~LayoutSink() { service_->Release(); }
  LayoutSink(const LayoutSink &) = delete;
  LayoutSink &operator=(const LayoutSink &) = delete;

  STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
    if (ppv == nullptr)
      return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfTextLayoutSink)) {
      *ppv = static_cast<ITfTextLayoutSink *>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++ref_count_; }
  STDMETHODIMP_(ULONG) Release() override {
    const ULONG count = --ref_count_;
    if (count == 0)
      delete this;
    return count;
  }

  // The one method of ITfTextLayoutSink (msctf.h): the context whose layout changed, the code
  // (create / change / destroy) and the view it happened in. All three are facts about a
  // notification this sink only ever receives for its own context, so the decision is made by
  // what the entry holds — a page on screen, an anchor to re-read — and not by these arguments.
  STDMETHODIMP OnLayoutChange(ITfContext *pic, TfLayoutCode lcode, ITfContextView *view) override {
    (void)pic;
    (void)lcode;
    (void)view;
    service_->note_layout_change(entry_, generation_);
    return S_OK;
  }

private:
  std::atomic<ULONG> ref_count_{1};
  TextService *service_;
  ContextEntry *entry_;
  std::uint64_t generation_;
};

// The thread's keyboard open/close state, read through one rule. Three places ask it — the
// open declaration, the hard-policy gate and the sink below — and a value that arrives as
// I4, UI4 or BOOL must not answer differently depending on which one asked. Empty means this
// compartment would not say (the read failed, or it holds a type none of the three); each
// caller keeps its own policy for that, because the two existing policies are deliberately
// not the same.
std::optional<bool> read_openclose(ITfCompartment *compartment) {
  if (compartment == nullptr)
    return std::nullopt;
  VARIANT value;
  VariantInit(&value);
  const HRESULT hr = compartment->GetValue(&value);
  std::optional<bool> state;
  if (SUCCEEDED(hr)) {
    if (value.vt == VT_I4)
      state = value.lVal != 0;
    else if (value.vt == VT_UI4)
      state = value.uintVal != 0;
    else if (value.vt == VT_BOOL)
      state = value.boolVal != VARIANT_FALSE;
  }
  VariantClear(&value);
  return state;
}

// R52: one notification per write of this thread's GUID_COMPARTMENT_KEYBOARD_OPENCLOSE,
// whoever made it. TSF gives the sink only the compartment's GUID, so the new value is read
// back and the previous one is what this service last saw. Presentation and privacy only: no
// decision in this TIP is made from a notification, and the hard-policy gate keeps reading the
// compartment itself when a key arrives.
class CompartmentSink final : public ITfCompartmentEventSink {
public:
  explicit CompartmentSink(TextService &service) : service_(&service) { service.AddRef(); }
  ~CompartmentSink() { service_->Release(); }
  CompartmentSink(const CompartmentSink &) = delete;
  CompartmentSink &operator=(const CompartmentSink &) = delete;

  STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
    if (ppv == nullptr)
      return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfCompartmentEventSink)) {
      *ppv = static_cast<ITfCompartmentEventSink *>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++ref_count_; }
  STDMETHODIMP_(ULONG) Release() override {
    const ULONG count = --ref_count_;
    if (count == 0)
      delete this;
    return count;
  }

  STDMETHODIMP OnChange(REFGUID rguid) override {
    (void)rguid; // registered on the open/close compartment alone
    service_->note_openclose_change();
    return S_OK;
  }

private:
  std::atomic<ULONG> ref_count_{1};
  TextService *service_;
};

} // namespace

// ---------------------------------------------------------------------------
// TextService — IUnknown
// ---------------------------------------------------------------------------

TextService::TextService() {
  wchar_t module_path[1024] = {};
  HMODULE module = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                         GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     reinterpret_cast<LPCWSTR>(&diag::diagf), &module);
  GetModuleFileNameW(module, module_path, 1024);
  diag::diagf("SERVICE_CREATED", "this=%p build=%s dll=%ls", static_cast<void *>(this),
        fusion::kBuildIdentity, module_path);
}

TextService::~TextService() {
  destroy_all_entries("destroy");
  // TSF deactivates before releasing, so Deactivate has normally closed this window already.
  // Closing it here too is what keeps a wake-up that arrived after the last entry went away from
  // finding a pointer to this service in the window's USERDATA slot.
  close_deferred_reset_window();
}

STDMETHODIMP TextService::QueryInterface(REFIID riid, void **ppv) {
  if (ppv == nullptr) {
    return E_POINTER;
  }
  if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfTextInputProcessor)) {
    *ppv = static_cast<ITfTextInputProcessor *>(this);
  } else if (IsEqualIID(riid, IID_ITfKeyEventSink)) {
    *ppv = static_cast<ITfKeyEventSink *>(this);
  } else if (IsEqualIID(riid, IID_ITfThreadMgrEventSink)) {
    *ppv = static_cast<ITfThreadMgrEventSink *>(this);
  } else if (IsEqualIID(riid, IID_ITfCompositionSink)) {
    *ppv = static_cast<ITfCompositionSink *>(this);
  } else if (IsEqualIID(riid, IID_ITfDisplayAttributeProvider)) {
    *ppv = static_cast<ITfDisplayAttributeProvider *>(this);
  } else {
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  AddRef();
  return S_OK;
}

STDMETHODIMP_(ULONG) TextService::AddRef() { return ++ref_count_; }

STDMETHODIMP_(ULONG) TextService::Release() {
  const ULONG count = --ref_count_;
  if (count == 0) {
    delete this;
  }
  return count;
}

// ---------------------------------------------------------------------------
// TextService — ITfTextInputProcessor
// ---------------------------------------------------------------------------

STDMETHODIMP TextService::Activate(ITfThreadMgr *ptim, TfClientId tid) {
  if (ptim == nullptr) {
    return E_INVALIDARG;
  }
#ifdef FUSION_WITH_FCITX5
  if (!backend_) {
    // P0-D OPEN: FusionHost startup is external to the DLL. The client object is
    // created unconditionally so a Host that becomes available later is reachable
    // through the bounded reconnect path on the normal key/context path; this
    // activation-time attempt only shortens the first-key latency.
    try {
      backend_ = std::make_unique<fusion::ipc::IpcBackend>(
          fusion::ipc::compute_pipe_name(), [](std::uint64_t cid) noexcept {
            diag::diagf("BIND_REFUSED", "cid=%" PRIu64, cid);
          });
      if (!backend_->ensure_link(std::chrono::milliseconds(200))) {
        const auto failure = backend_->last_connect_failure();
        // The aggregate used to be the whole message; the stage, the Win32 code
        // and — for the identity check — whether an API failed or the server was
        // somebody else are what tell the four cases apart.
        diag::diagf("IPC_HOST_UNREACHABLE",
              "stage=%s win32=%lu identity=%s fail-open PASS, reconnect armed",
              connect_stage_name(failure.stage), failure.win32_error,
              identity_failure_name(failure.identity));
        // Fail open: activate without a link, all keys PASS until a Host answers.
      }
    } catch (const std::exception &error) {
      diag::diagf("IPC_HOST_CONNECT_FAILED", "%s, fail-open PASS", error.what());
      // Fail open: activate without a link.
    }
  }
#endif
  thread_mgr_ = ComRef<ITfThreadMgr>(ptim);
  thread_mgr_->AddRef();
  client_id_ = tid;
  // Composition styling is presentation only: without atoms the preedit is still
  // projected (text + caret), just unstyled.
  display_atoms_ = register_display_attribute_atoms();
  if (!display_atoms_.valid())
    diag::diagf("DISPLAY_ATTRIBUTE", "atoms-unavailable");
  auto keystroke_mgr = thread_mgr_.as<ITfKeystrokeMgr>(IID_ITfKeystrokeMgr);
  // fForeground=TRUE: the sink takes the foreground key-event position, which
  // is how a keyboard TIP actually receives OnKeyDown deliveries.
  if (!keystroke_mgr ||
      FAILED(keystroke_mgr->AdviseKeyEventSink(tid, static_cast<ITfKeyEventSink *>(this), TRUE))) {
    diag::diagf("ACTIVATE", "advise-key-failed");
    Deactivate();
    return E_FAIL;
  }
  auto source = thread_mgr_.as<ITfSource>(IID_ITfSource);
  if (!source || FAILED(source->AdviseSink(IID_ITfThreadMgrEventSink,
                                           static_cast<ITfThreadMgrEventSink *>(this),
                                           &thread_event_cookie_))) {
    diag::diagf("ACTIVATE", "advise-thread-events-failed");
    Deactivate();
    return E_FAIL;
  }
  // U6: declare the thread's keyboard open/close compartment open at activation. This
  // covers the thread as it is at activation; a document manager that appears later is
  // declared once in OnSetFocus, and no key path writes the compartment (see
  // declare_keyboard_open).
  //
  // R52: the sink is installed first, so this activation's own declaration is itself one
  // logged change rather than a write that happened before anyone was listening.
  advise_openclose_sink();
  declare_keyboard_open("activation");
  diag::diagf("ACTIVATE", "tid=%lu", static_cast<unsigned long>(tid));
  return S_OK;
}

STDMETHODIMP TextService::Deactivate() {
  diag::diagf("DEACTIVATE", "tid=%lu entries=%zu", static_cast<unsigned long>(client_id_),
        registry_.size());
  // U6: the next activation starts a new tracking set (the previous window pointers
  // are no longer meaningful).
  open_declarations_.clear();
  if (thread_mgr_) {
    if (auto keystroke_mgr = thread_mgr_.as<ITfKeystrokeMgr>(IID_ITfKeystrokeMgr)) {
      keystroke_mgr->UnadviseKeyEventSink(client_id_);
    }
    if (thread_event_cookie_ != 0) {
      if (auto source = thread_mgr_.as<ITfSource>(IID_ITfSource)) {
        source->UnadviseSink(thread_event_cookie_);
      }
      thread_event_cookie_ = 0;
    }
  }
  // R52: the notification goes before anything else this teardown does, so a compartment write
  // made while the service is unloading cannot arrive at a sink whose service is halfway gone.
  unadvise_openclose_sink();
  // R51: the thread is losing its TSF activation, so a wake-up posted to it may never be
  // delivered. Every entry still holding an armed reset is flushed here, on the thread that
  // armed it, outside an edit session; the teardown door below is the backstop for entries
  // destroyed after this point.
  registry_.visit([&](ContextEntry &entry) {
    flush_backend_reset(entry, ResetSource::Deactivate);
    return false;
  });
  close_deferred_reset_window();
  if (lifecycle_obligation(LifecycleEvent::Deactivate).end_context)
    destroy_all_entries("deactivate");
  client_id_ = TF_CLIENTID_NULL;
  // R53 measurement: the last key may still be waiting for its K, and a T that answered TRUE
  // with no K is only knowable at the next key — or here, where the thread stops receiving them.
  key_pairing().flush();
  diag::diagf("KEY_PAIRING", "%s", key_pairing().summary().c_str());
  // TSF contract: release the thread manager before returning.
  thread_mgr_.reset();
  return S_OK;
}

void TextService::destroy_all_entries(const char *reason) {
  registry_.clear(reason,
                  [this](ContextEntry &entry, const char *why) { reconcile_context_teardown(entry, why); });
}

void TextService::reconcile_context_teardown(ContextEntry &entry, const char *reason,
                                             ResetSource reset_source) {
  // Accounting happens before the ledger and the queue are dropped, so a teardown
  // records what it could not settle instead of silently erasing responsibility
  // (D072 §25.2). The user-visible disposition of that responsibility stays
  // P0-A/P0-B, so nothing is fabricated here.
  const TeardownSummary summary =
      summarize_teardown(entry.semantic.core().records(), entry.semantic.pending().size());
  const std::uint64_t context_id = entry.semantic.context_id();
  hide_candidate_page(entry); // no candidate page survives its context teardown
  // R51: the last door this entry can still answer through. Flushing before `destroy()` means
  // the Host context is reset while it still exists and then unbound, so no entry is ever
  // dropped with a reset left armed. Outside an edit session, so the call runs here rather
  // than being posted.
  flush_backend_reset(entry, reset_source);
  entry.semantic.destroy(); // unbind the Host context; Core::fence() -> explicit terminals
  entry.generation++;       // late edit sessions / pumps can no longer match this entry
  if (summary.needs_audit()) {
    ++unresolved_teardowns_;
    std::size_t fenced_uncertain = 0;
    std::size_t fenced_no_effect = 0;
    for (const fusion::Record &record : entry.semantic.core().records()) {
      if (record.uncertain)
        ++fenced_uncertain;
      if (record.terminal == fusion::Terminal::FailedNoEffect)
        ++fenced_no_effect;
    }
    diag::diagf("CONTEXT_TEARDOWN",
          "reason=%s cid=%" PRIu64 " owned=%zu pending_effects=%zu uncertain=%zu queued=%zu "
          "fenced_uncertain=%zu fenced_no_effect=%zu unresolved_teardowns=%" PRIu64,
          reason, context_id, summary.records, summary.pending_effects, summary.uncertain,
          summary.queued, fenced_uncertain, fenced_no_effect, unresolved_teardowns_);
  } else {
    diag::diagf("CONTEXT_TEARDOWN", "reason=%s cid=%" PRIu64 " owned=%zu clean=1", reason, context_id,
          summary.records);
  }
}

// ---------------------------------------------------------------------------
// TextService — ITfKeyEventSink
// ---------------------------------------------------------------------------

STDMETHODIMP TextService::OnSetFocus(BOOL fForeground) {
  // Thread-level foreground notification. D072 §9: focus is not a semantic
  // incarnation, so this only records the transition; no context is rebound,
  // reset or ended. Losing the foreground is a presentation event: hide any
  // candidate page we show, but keep the projected page and every semantic
  // record intact so a later dispatch can re-present it.
  const LifecycleObligation obligation = lifecycle_obligation(LifecycleEvent::ThreadForeground);
  if (!fForeground) {
    registry_.visit([&](ContextEntry &entry) {
      hide_candidate_page(entry);
      return false;
    });
  }
  diag::diagf("FOCUS_FOREGROUND", "fg=%d entries=%zu end_context=%d", fForeground ? 1 : 0,
        registry_.size(), obligation.end_context ? 1 : 0);
  return S_OK;
}

STDMETHODIMP TextService::OnTestKeyDown(ITfContext *pic, WPARAM wparam, LPARAM lparam,
                                        BOOL *pfEaten) {
  // Eligibility only: no engine consumption prediction or dispatch in T.
  // An application that consults T must receive TRUE to route the key to K, so T
  // claims what the engine is ready to receive — except a key the engine would only
  // hand back, which the application handles itself. A claim made here cannot be
  // retracted in K: the application routes the key to the TIP and does not deliver it
  // natively when K answers "not eaten", so an overstated claim loses the key (R36
  // Return in Notepad-- 3.4; R37 the editing keys in WeChat; R53 F2/F5 in Explorer, and
  // every letter after the Shift toggle to English in Notepad++). The gate is the narrowest
  // set engine_has_work_for can state honestly — the measured idle-forwarded keys, the keys
  // whose engine handling needs a live composition, and the state the engine itself reported
  // for this context — because a configured Fcitx hotkey on one of those keys is handled
  // with no composition and would be swallowed by a wider rule.
  if (pfEaten == nullptr)
    return E_INVALIDARG;
  *pfEaten = FALSE;
  // R53 measurement: count every T with the answer it actually gave, on every return path —
  // the re-entrant and refusal paths answer too, and omitting them invents an unmatched K.
  // OnKeyDown counts every K before its own refusal paths; T is now the same.
  auto record_test_key = [&]() {
    return key_pairing().on_test_key(key_event_id(wparam, lparam), *pfEaten != FALSE);
  };
  if (!pic) {
    (void)record_test_key();
    return S_OK;
  }
  if (handling_key_) {
    // Preserve routing to K for explicit recovery; T itself takes no ownership.
    if (auto *entry = find_entry(pic))
      *pfEaten = entry->cleanup.pending() || entry->semantic.pass_probe() != fusion::Pass::Clear;
    (void)record_test_key();
    return S_OK;
  }
  ContextEntry *entry = resolve_or_create_entry(pic);
  if (!entry) {
    (void)record_test_key();
    return S_OK;
  }
  const auto action = physical_key(wparam, lparam);
  // The application may deliver only T or only K, so both record the press a
  // modifier-only release could settle; a key-down of anything else ends it.
  entry->semantic.observe_key_down(action);
  bool mapped = entry->semantic.routes_key(action) && entry->semantic.engine_has_work_for(action);
  *pfEaten = entry->cleanup.pending() || entry->semantic.pass_probe() != fusion::Pass::Clear ||
             (mapped && hard_policy_allows(*entry));
  // R53 measurement: the sequence number pairs this line with the `KEY_ARRIVAL` line of the
  // same physical key. An ordinary key's `BACKEND` line carries no seq, so the log can answer
  // "did T and K pair" through the arrival without ever naming the key.
  const std::uint64_t seq = record_test_key();
  if (const char *mod = modifier_name(wparam, lparam)) {
    // T answers eligibility and dispatches nothing, so the two fields a dispatch would answer
    // are written here as the constants they are — the key was not sent and has no result.
    // The dispatch half of the same press is the `BACKEND` line in OnKeyDown.
    diag::diagf("TEST_KEY", "mod=%s down eligible=%d seq=%" PRIu64 " sent=0 result=none", mod,
          *pfEaten ? 1 : 0, seq);
  } else {
    diag::diagf("TEST_KEY", "seq=%" PRIu64 " eligible=%d sent=0 result=none", seq, *pfEaten ? 1 : 0);
  }
  return S_OK;
}

STDMETHODIMP TextService::OnTestKeyUp(ITfContext *pic, WPARAM wparam, LPARAM lparam,
                                      BOOL *pfEaten) {
  if (pfEaten == nullptr) {
    return E_INVALIDARG;
  }
  *pfEaten = FALSE;
  if (pic == nullptr || handling_key_) {
    return S_OK;
  }
  ContextEntry *entry = find_entry(pic);
  if (entry == nullptr) {
    return S_OK;
  }
  auto action = physical_key(wparam, lparam);
  action.release = true;
  // Only the Shift key-ups this shell relayed are claimed, and only so that OnKeyUp is
  // reached at all: the engine decides whether the press completed one of its own
  // modifier-only bindings (Hotkey/AltTriggerKeys). Every other key-up stays the
  // application's, exactly as before. The answer is the same predicate OnKeyUp uses, so T
  // never claims a release K would refuse.
  *pfEaten = release_admissible(*entry, action);
  const std::uint64_t seq = key_pairing().on_test_key_up(key_event_id(wparam, lparam));
  if (const char *mod = modifier_name(wparam, lparam)) {
    // As in T for a press: the release test claims or declines, it never dispatches. Whether
    // the release reached the engine and what it answered is the `BACKEND` line in OnKeyUp.
    diag::diagf("TEST_KEY_UP", "mod=%s up eligible=%d seq=%" PRIu64 " sent=0 result=none", mod,
          *pfEaten ? 1 : 0, seq);
  } else {
    diag::diagf("TEST_KEY_UP", "seq=%" PRIu64 " eligible=%d sent=0 result=none", seq, *pfEaten ? 1 : 0);
  }
  return S_OK;
}

STDMETHODIMP TextService::OnKeyUp(ITfContext *pic, WPARAM wparam, LPARAM lparam, BOOL *pfEaten) {
  if (pfEaten == nullptr) {
    return E_INVALIDARG;
  }
  *pfEaten = FALSE;
  if (pic == nullptr) {
    return S_OK;
  }
  if (handling_key_) {
    return S_OK; // a key-up never nests inside another key's ownership handling
  }
  ContextEntry *entry = find_entry(pic);
  if (entry == nullptr) {
    return S_OK;
  }
  auto action = physical_key(wparam, lparam);
  action.release = true;
  if (!entry->semantic.routes_release(action)) {
    return S_OK; // every other key-up is the application's and is not even logged
  }
  // The release goes through the same gates a key-down does, in the same order, and through
  // the very predicate T used: hard policy first (a closed or disabled context never
  // receives it), then the outstanding work this context still owes the document, then the
  // ledger. A release that arrives while that work is unresolved is dropped rather than
  // settled out of order — the engine's own ModifierOnlyKeyTimeout expires the press it
  // recorded.
  if (!release_admissible(*entry, action)) {
    if (const char *mod = modifier_name(wparam, lparam)) {
      // A declined release is the event R52 needs: which modifier, and which of the three
      // gates it stopped at. Same fields, one shape that survives the privacy policy.
      diag::diagf("RELEASE_DECLINED", "mod=%s up policy=%d cleanup=%d pending=%zu user=%d", mod,
            hard_policy_allows(*entry) ? 1 : 0, entry->cleanup.pending() ? 1 : 0,
            entry->semantic.pending().size(),
            entry->semantic.pass_probe() != fusion::Pass::Clear ? 1 : 0);
    } else {
      diag::diagf("RELEASE_DECLINED", "vk=0x%03llX policy=%d cleanup=%d pending=%zu user=%d",
            static_cast<unsigned long long>(wparam), hard_policy_allows(*entry) ? 1 : 0,
            entry->cleanup.pending() ? 1 : 0, entry->semantic.pending().size(),
            entry->semantic.pass_probe() != fusion::Pass::Clear ? 1 : 0);
    }
    return S_OK;
  }
  entry->semantic.retire_terminals();
  auto lifetime_guard = hold_entry(entry);
  handling_key_ = true;
  const std::uint64_t seq = key_pairing().on_key_up(key_event_id(wparam, lparam));
  const SemanticDecision decision = entry->semantic.release_key(action);
  if (const char *mod = modifier_name(wparam, lparam)) {
    diag::diagf("BACKEND", "mod=%s up sent=%d result=%s route=%s ops=%zu seq=%" PRIu64, mod,
          decision.backend_session_id != 0 ? 1 : 0, dispatch_result(decision),
          route_name(decision.route), decision.frontend.size(), seq);
  } else {
    diag::diagf("BACKEND", "symbolic=%s route=%s eaten=%d ops=%zu", decision.symbolic.c_str(),
          route_name(decision.route), decision.eaten ? 1 : 0, decision.frontend.size());
  }
  if (decision.route != SemanticDecision::Route::FailOpen &&
      decision.route != SemanticDecision::Route::CancelledRecovery) {
    // The engine answers a modifier-only release with the same ordered document work a
    // key-down produces — in the measured case the commit of what was composing and the
    // cleared preedit. It settles through the one path that owns document writes, in
    // order, once; `pfEaten` is left false because the release owns no pass barrier of
    // its own (there is no physical key to hand back: the application's `Shift` key-up
    // was already claimed in T).
    settle_frontend_work(*entry, decision, nullptr, nullptr);
    if (decision.eaten) {
      *pfEaten = TRUE;
    }
    sync_candidate_view(*entry);
  }
  entry->semantic.retire_terminals();
  handling_key_ = false;
  return S_OK;
}

STDMETHODIMP TextService::OnPreservedKey(ITfContext *pic, REFGUID rguid, BOOL *pfEaten) {
  (void)pic;
  (void)rguid;
  if (pfEaten == nullptr) {
    return E_INVALIDARG;
  }
  *pfEaten = FALSE;
  return S_OK;
}

STDMETHODIMP TextService::OnKeyDown(ITfContext *pic, WPARAM wparam, LPARAM lparam, BOOL *pfEaten) {
  if (pfEaten == nullptr) {
    return E_INVALIDARG;
  }
  *pfEaten = FALSE;
  if (pic == nullptr) {
    return S_OK;
  }
  // R53 measurement: every K is counted, including the ones this service refuses, because the
  // counters answer "did the host call T and K for the same key" and a refusal is still a K.
  const std::uint64_t seq = key_pairing().on_key_down(key_event_id(wparam, lparam));
  if (key_pairing().summary_due())
    diag::diagf("KEY_PAIRING", "%s", key_pairing().summary().c_str());
  if (handling_key_) {
    // D072 §7.5: key-callback reentrancy is not assumed impossible; refuse to
    // nest ownership handling.
    diag::diagf("REENTRANT_KEY", "vk=0x%03llX", static_cast<unsigned long long>(wparam));
    if (auto *current = find_entry(pic);
        current &&
        (current->cleanup.pending() || current->semantic.pass_probe() != fusion::Pass::Clear)) {
      const auto cancelled = current->semantic.cancel_pass_recovery();
      diag::diagf("CANCELLED_RECOVERY", "reentrant key.seq=%" PRIu64, cancelled.sequence);
      *pfEaten = TRUE;
      current->semantic.retire_terminals();
    }
    return S_OK;
  }
  ContextEntry *entry = resolve_or_create_entry(pic);
  if (entry == nullptr) {
    diag::diagf("UNKNOWN_CONTEXT", "vk=0x%03llX ctx=%p", static_cast<unsigned long long>(wparam),
          static_cast<void *>(pic));
    return S_OK; // fail-open: the key stays application-owned
  }
  auto lifetime_guard = hold_entry(entry);
  handling_key_ = true;
  const bool policy_allows = hard_policy_allows(*entry);
  const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
  const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
  const bool win = (GetKeyState(VK_LWIN) & 0x8000) != 0 || (GetKeyState(VK_RWIN) & 0x8000) != 0;
  const KeyAction action = physical_key(wparam, lparam);
  diag_key_arrival(pic, wparam, lparam, entry->semantic.context_id(), seq);
  diag::diagf("CLASSIFY", "type=%d policy=%d ctrl=%d alt=%d win=%d", static_cast<int>(action.type),
        policy_allows ? 1 : 0, ctrl ? 1 : 0, alt ? 1 : 0, win ? 1 : 0);

  dispatch_key_action(*entry, action, pfEaten, policy_allows, modifier_name(wparam, lparam));
  handling_key_ = false;
  return S_OK;
}

void TextService::dispatch_key_action(ContextEntry &entry, const KeyAction &action, BOOL *pfEaten,
                                      bool policy_allows, const char *mod) {
  entry.semantic.retire_terminals();
  if (entry.cleanup.pending()) {
    schedule_cleanup(entry);
    const auto outcome = entry.recovery.on_blocked(
        entry.semantic, action, KeyRecovery::BlockReason::Cleanup, recovery_log,
        [&](const KeyAction &held) { return replay_key(entry, held); },
        [&](char32_t ch) { write_forwarded_character(entry, ch); },
        [&] { entry.cleanup.reconciled(); });
    if (outcome == KeyRecovery::RecoveryOutcome::Held) {
      *pfEaten = TRUE;
      entry.semantic.retire_terminals();
      return;
    }
  }
  bool held = false;
  bool recovered = false;
  if (!continue_current_key(
          [&] { return entry.semantic.pass_probe(); },
          [&] {
            entry.recovery.drain_prior_effect(
                entry.semantic, recovery_log, [&] { drain_frontend_work(entry); },
                [&](const PendingWork &work) { drain_effect_work(entry, work); });
          },
          [&] {
            const auto outcome = entry.recovery.on_blocked(
                entry.semantic, action, recovery_block_reason(entry), recovery_log,
                [&](const KeyAction &held_action) { return replay_key(entry, held_action); },
                [&](char32_t ch) { write_forwarded_character(entry, ch); },
                [&] { entry.cleanup.reconciled(); });
            if (outcome == KeyRecovery::RecoveryOutcome::Held) {
              *pfEaten = TRUE;
              held = true;
            } else {
              recovered = true; // non-character: blockers are gone, continue this key
            }
          })) {
    if (held || !recovered) {
      if (!held)
        *pfEaten = TRUE;
      entry.semantic.retire_terminals();
      return;
    }
  }
  const SemanticDecision decision = entry.semantic.begin_key(action, policy_allows);
  if (mod != nullptr) {
    diag::diagf("BACKEND", "mod=%s down sent=%d result=%s route=%s", mod,
          decision.backend_session_id != 0 ? 1 : 0, dispatch_result(decision),
          route_name(decision.route));
  } else {
    diag::diagf("BACKEND", "symbolic=%s intent=%d route=%s eaten=%d", decision.symbolic.c_str(),
          static_cast<int>(decision.intent), route_name(decision.route), decision.eaten ? 1 : 0);
  }

  if (entry.semantic.real_frontend()) {
    // Observability (D072 §21): disconnect / reconnect / incarnation / connection
    // moves on the real product path, with the semantic-readiness answer.
    const fusion::LinkStatus link = entry.semantic.link_status();
    const bool moved = !entry.link_observed || link.state != entry.observed_link.state ||
                       link.host_incarnation != entry.observed_link.host_incarnation ||
                       link.connection_generation != entry.observed_link.connection_generation;
    if (moved) {
      diag::diagf("LINK", "state=%d incarnation=%llu generation=%llu semantic_ready=%d route=%s",
            static_cast<int>(link.state), static_cast<unsigned long long>(link.host_incarnation),
            static_cast<unsigned long long>(link.connection_generation),
            entry.semantic.semantic_ready() ? 1 : 0, route_name(decision.route));
      entry.observed_link = link;
      entry.link_observed = true;
    }
  }

  if (decision.backend_session_id)
    diag::diagf("FCITX_BATCH", "session=%" PRIu64 " stimulus=%" PRIu64 " ops=%zu",
          decision.backend_session_id, decision.stimulus_id, decision.operation_count);
  if (entry.semantic.real_frontend() && decision.route != SemanticDecision::Route::FailOpen &&
      decision.route != SemanticDecision::Route::CancelledRecovery) {
    settle_frontend_work(entry, decision, pfEaten, &action);
    sync_candidate_view(entry);
    return;
  }
  switch (decision.route) {
  case SemanticDecision::Route::Pass:
    if (entry.recovery.handle_pass_key(
            entry.semantic, decision, &action, recovery_block_reason(entry), recovery_log,
            [&] { drain_frontend_work(entry); },
            [&](const PendingWork &work) { drain_effect_work(entry, work); },
            [&] { return reject_cleanup_work(entry); },
            [&](const KeyAction &held) { return replay_key(entry, held); },
            [&](char32_t ch) { write_forwarded_character(entry, ch); },
            [&] { entry.cleanup.reconciled(); }))
      *pfEaten = TRUE;
    break;
  case SemanticDecision::Route::State:
    handle_owned_state(entry, decision);
    *pfEaten = TRUE;
    break;
  case SemanticDecision::Route::Effect:
    handle_owned_effect(entry, decision);
    *pfEaten = TRUE;
    break;
  case SemanticDecision::Route::Reject:
    // Already settled inside begin_key: explicit FailedNoEffect terminal.
    handle_reject_cleanup(entry);
    *pfEaten = TRUE;
    break;
  case SemanticDecision::Route::FailOpen:
    // D072 §4: fail-open is allowed before ownership only.
    diag::diagf("OWN_FAIL_OPEN", "vk=0x%03llX policy=%d", static_cast<unsigned long long>(action.virtual_key),
          policy_allows ? 1 : 0);
    if (entry.recovery.handle_pass_key(
            entry.semantic, decision, &action, recovery_block_reason(entry), recovery_log,
            [&] { drain_frontend_work(entry); },
            [&](const PendingWork &work) { drain_effect_work(entry, work); },
            [&] { return reject_cleanup_work(entry); },
            [&](const KeyAction &held) { return replay_key(entry, held); },
            [&](char32_t ch) { write_forwarded_character(entry, ch); },
            [&] { entry.cleanup.reconciled(); }))
      *pfEaten = TRUE;
    break;
  case SemanticDecision::Route::CancelledRecovery:
    *pfEaten = TRUE;
    break;
  }
  if (entry.semantic.real_frontend())
    sync_candidate_view(entry); // a fenced/failed real dispatch hides a stale page
  entry.semantic.retire_terminals();
}

// ---------------------------------------------------------------------------
// TextService — ITfThreadMgrEventSink
// ---------------------------------------------------------------------------

STDMETHODIMP TextService::OnInitDocumentMgr(ITfDocumentMgr *pdim) {
  const LifecycleObligation obligation = lifecycle_obligation(LifecycleEvent::DocumentCreated);
  diag::diagf("DOCMGR_INIT", "dim=%p entries=%zu end_context=%d", static_cast<void *>(pdim),
        registry_.size(), obligation.end_context ? 1 : 0);
  return S_OK;
}

STDMETHODIMP TextService::OnUninitDocumentMgr(ITfDocumentMgr *pdim) {
  const LifecycleObligation obligation = lifecycle_obligation(LifecycleEvent::DocumentDestroyed);
  // U6: a destroyed document manager is no longer a window this service has declared.
  // Forgetting it frees the identity (and, at the bound, the capacity) for a later
  // window that reuses the same pointer value; keeping it would make that window look
  // already-declared.
  open_declarations_.forget(pdim);
  const auto result = registry_.erase_document(
      pdim, obligation.end_context,
      [this](ContextEntry &item, const char *reason) { reconcile_context_teardown(item, reason); });
  // ENTRY_DESTROY names every reclaimed entry when the document held more than one.
  diag::diagf("DOCMGR_UNINIT", "dim=%p cid=%" PRIu64 " known=%d reclaimed=%zu entries=%zu",
        static_cast<void *>(pdim), result.first_cid, result.reclaimed != 0 ? 1 : 0,
        result.reclaimed, registry_.size());
  return S_OK;
}

STDMETHODIMP TextService::OnSetFocus(ITfDocumentMgr *pdimFocus, ITfDocumentMgr *pdimPrevFocus) {
  // D072 §9: focus loss is not by itself an epoch advance or a composition
  // termination, so the previous context keeps its Fusion identity, Host binding
  // and projection. This records the real transition and what was attached to
  // each document manager at that moment, which is the evidence the OPEN
  // continuity sub-boundary needs.
  const LifecycleObligation obligation = lifecycle_obligation(LifecycleEvent::FocusChanged);
  registry_.touch_top(pdimFocus);
  const auto in_focus = registry_.count_recorded(pdimFocus);
  const auto in_previous = registry_.count_recorded(pdimPrevFocus);
  diag::diagf("FOCUS_CHANGED",
        "dim=%p prev=%p entries=%zu in_focus=%zu in_previous=%zu end_context=%d reset_epoch=0",
        static_cast<void *>(pdimFocus), static_cast<void *>(pdimPrevFocus), registry_.size(),
        in_focus, in_previous, obligation.end_context ? 1 : 0);
  // U6: a document manager this service has not seen is a new application window.
  // Declaring the open default here (and never from a key path) means a new window
  // starts open while a Ctrl+Space close made before the first key still holds. A
  // lazily created semantic entry is not used as the window signal. Tracking is
  // released in OnUninitDocumentMgr, so a reused manager identity counts as new; at
  // the capacity bound a further manager is left undeclared rather than forgetting one
  // already declared.
  if (pdimFocus != nullptr && pdimFocus != pdimPrevFocus) {
    switch (open_declarations_.mark_new(pdimFocus)) {
    case OpenDeclarationTracker::Mark::Added:
      declare_keyboard_open("new_document");
      break;
    case OpenDeclarationTracker::Mark::AlreadyTracked:
      break; // this window was declared already: the user's choice stays final
    case OpenDeclarationTracker::Mark::AtCapacity:
      diag::diagf("KEYBOARD_OPEN", "declared reason=new_document skipped=tracking-capacity");
      break;
    }
  }
  // Presentation only (D072 §9): a candidate page attached to the document that
  // just lost focus must not stay visible or actionable in the wrong focused
  // context. The page obligation here is presentation alone: no Host unbind, no
  // incarnation advance, no projection or semantic-state discard. When focus
  // returns, the next admitted dispatch re-presents through sync_candidate_view.
  if (pdimPrevFocus != nullptr && pdimPrevFocus != pdimFocus) {
    registry_.visit_document(pdimPrevFocus, [&](ContextEntry &entry) {
      hide_candidate_page(entry);
      // R51: a separate, narrower obligation than the page above, and not what it looks
      // like. Focus leaving the document is not the application ending this input: the
      // composition may well live on behind the lost focus, and then nothing was armed, so
      // this call issues no reset, logs nothing and changes nothing. What it does run is only
      // the intent `note_composition_terminated()` already armed — `flush_backend_reset`
      // answers that flag and clears it, so this door is here to keep an armed intent from
      // outliving the typing that made it. It runs directly, rather than being posted,
      // because this callback carries no edit cookie and is already on the thread the reset
      // belongs to; when it gets there first, the wake-up it beat drains to an empty intent
      // and the reset still happens exactly once.
      flush_backend_reset(entry, ResetSource::FocusOut);
    });
  }
  return S_OK;
}

void TextService::touch_focused_top(ITfContext *popping) {
  ComRef<ITfDocumentMgr> document;
  if (thread_mgr_ && SUCCEEDED(thread_mgr_->GetFocus(document.out())))
    registry_.touch_top(document.get(), popping);
}

STDMETHODIMP TextService::OnPushContext(ITfContext *pic) {
  touch_focused_top(nullptr);
  // D072 §9/§18: a pushed context is not by itself a semantic discontinuity of the
  // previous one, and push/pop behaviour is UNFROZEN until real execution
  // provides evidence. A pushed context is represented by its own Fusion context,
  // created lazily on its first use; nothing is ended or rebound here.
  const LifecycleObligation obligation = lifecycle_obligation(LifecycleEvent::ContextPushed);
  ContextEntry *entry = pic != nullptr ? find_entry(pic) : nullptr;
  diag::diagf("CONTEXT_PUSH", "ctx=%p cid=%" PRIu64 " known=%d entries=%zu end_context=%d",
        static_cast<void *>(pic), entry != nullptr ? entry->semantic.context_id() : 0,
        entry != nullptr ? 1 : 0, registry_.size(), obligation.end_context ? 1 : 0);
  if (obligation.end_context && entry != nullptr) {
    registry_.erase(*entry, "push",
        [this](ContextEntry &item, const char *reason) { reconcile_context_teardown(item, reason); });
  } else if (entry != nullptr) {
    // The entry lives on, but a context first seen before this push was advised only when
    // it was created. Push is the moment TSF says this context is being worked on, so it
    // is the moment its layout notifications have to start arriving. Idempotent.
    advise_layout_sink(*entry);
  }
  return S_OK;
}

STDMETHODIMP TextService::OnPopContext(ITfContext *pic) {
  touch_focused_top(pic);
  const LifecycleObligation obligation = lifecycle_obligation(LifecycleEvent::ContextPopped);
  ContextEntry *entry = pic != nullptr ? find_entry(pic) : nullptr;
  diag::diagf("CONTEXT_POP", "ctx=%p cid=%" PRIu64 " known=%d entries=%zu end_context=%d",
        static_cast<void *>(pic), entry != nullptr ? entry->semantic.context_id() : 0,
        entry != nullptr ? 1 : 0, registry_.size(), obligation.end_context ? 1 : 0);
  if (obligation.end_context && entry != nullptr) {
    diag::diagf("ENTRY_FENCE", "pop cid=%" PRIu64, entry->semantic.context_id());
    registry_.erase(*entry, "pop",
        [this](ContextEntry &item, const char *reason) { reconcile_context_teardown(item, reason); });
  } else if (entry != nullptr) {
    // Popped but not torn down: this context is no longer the one being edited, so a
    // layout change in it must not re-place a candidate window that belongs elsewhere.
    // The next push re-advises. The erased path unadvises through the destructor.
    entry->release_layout_sink();
    // R51: popped and still alive, but this context is no longer the one being edited, so a
    // preedit it left behind on the Host must not stay up while another context takes over.
    // No edit cookie here either: the reset runs directly.
    flush_backend_reset(*entry, ResetSource::Pop);
  }
  return S_OK;
}

// ---------------------------------------------------------------------------
// TextService — ITfDisplayAttributeProvider
// ---------------------------------------------------------------------------

STDMETHODIMP TextService::EnumDisplayAttributeInfo(IEnumTfDisplayAttributeInfo **ppEnum) {
  return create_display_attribute_enum(ppEnum);
}

STDMETHODIMP TextService::GetDisplayAttributeInfo(REFGUID guid, ITfDisplayAttributeInfo **ppInfo) {
  return create_display_attribute_info(guid, ppInfo);
}

// ---------------------------------------------------------------------------
// TextService — ITfCompositionSink
// ---------------------------------------------------------------------------

STDMETHODIMP TextService::OnCompositionTerminated(TfEditCookie ecWrite,
                                                  ITfComposition *pComposition) {
  registry_.visit([&](ContextEntry &entry) {
    const auto callback_identity = qi<IUnknown>(pComposition, IID_IUnknown);
    const auto live_identity = qi<IUnknown>(entry.composition, IID_IUnknown);
    if (callback_identity && callback_identity.get() == live_identity.get()) {
      // Accounting for the external authority event (D072 §9): report what the
      // reconciliation had to settle, so an externally destroyed composition is
      // auditable rather than silently absorbed.
      const TeardownSummary before =
          summarize_teardown(entry.semantic.core().records(), entry.semantic.pending().size());
      if (entry.self_end.terminated(entry.generation, callback_identity.get(), [&] {
            entry.semantic.note_composition_terminated();
            entry.cleanup.reconciled();
          })) {
        diag::diagf("COMPOSITION_SELF_END", "cid=%" PRIu64, entry.semantic.context_id());
        // R51: this path re-arms the intent the cleanup session just armed, and if that wake-up
        // has already been spent the re-arm would otherwise sit unanswered. Asking again is the
        // idempotent move: while the wake-up is still queued the arm coalesces into it and
        // nothing extra is posted, and the reset itself runs only while the intent is armed.
        request_backend_reset(entry, ResetSource::Terminated);
        return true;
      }
      // External authority event (D072 §9): reconcile the projection; queued
      // and pending work reaches explicit terminals, never silent loss. The text
      // the app keeps loses its composition styling (presentation only).
      ITfRange *terminated_range = nullptr;
      if (SUCCEEDED(entry.composition->GetRange(&terminated_range)) && terminated_range) {
        ComRef<ITfRange> held(terminated_range);
        if (!clear_display_attributes(entry.context, held.get(), ecWrite))
          diag::diagf("DISPLAY_ATTRIBUTE", "clear-failed terminated");
      }
      entry.composition->Release();
      entry.composition = nullptr;
      hide_candidate_page(entry); // the composition the candidates belonged to is gone
      diag::diagf("COMPOSITION_TERMINATED",
            "cid=%" PRIu64 " owned=%zu pending_effects=%zu uncertain=%zu queued=%zu remaining=%zu",
            entry.semantic.context_id(), before.records, before.pending_effects, before.uncertain,
            before.queued, entry.semantic.pending().size());
      // R51: the app ended the composition, so the Host still holds a preedit for input that
      // no longer exists. `ecWrite` is TSF's edit cookie, so this callback is the one place the
      // reset may not be attempted: hand the wake-up to this thread's loop instead.
      request_backend_reset(entry, ResetSource::Terminated);
      return true;
    }
    return false;
  });
  return S_OK;
}

// ---------------------------------------------------------------------------
// Entry management and internal API
// ---------------------------------------------------------------------------

std::shared_ptr<ContextEntry> TextService::hold_entry(ContextEntry *entry) {
  return registry_.hold_entry(entry);
}

ContextEntry *TextService::find_entry(ITfContext *pic) {
  return registry_.find_entry(pic);
}

ContextEntry *TextService::find_entry_alive(void *entry, std::uint64_t generation) {
  return registry_.find_entry_alive(entry, generation);
}

ContextEntry *TextService::resolve_or_create_entry(ITfContext *pic) {
  const auto teardown = [this](ContextEntry &item, const char *reason) {
    reconcile_context_teardown(item, reason, ResetSource::Evict);
  };
#ifdef FUSION_WITH_FCITX5
  auto *entry = registry_.resolve(pic, thread_mgr_.get(), backend_.get(), teardown);
#else
  auto *entry = registry_.resolve(pic, thread_mgr_.get(), &backend_, teardown);
#endif
  // Idempotent, and cheap when already advised: an entry whose sink was released by a
  // pop gets one back the first time it is used again.
  if (entry != nullptr)
    advise_layout_sink(*entry);
  return entry;
}

class InputScopeProbe final : public ITfEditSession {
public:
  InputScopeProbe(std::shared_ptr<ContextEntry> entry, std::uint64_t generation)
      : entry_(std::move(entry)), generation_(generation) {}

  STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
    if (ppv == nullptr)
      return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfEditSession)) {
      *ppv = static_cast<ITfEditSession *>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
  STDMETHODIMP_(ULONG) Release() override {
    const ULONG count = --refs_;
    if (count == 0)
      delete this;
    return count;
  }

  STDMETHODIMP DoEditSession(TfEditCookie ec) override {
    if (!entry_ || entry_->generation != generation_ || entry_->context == nullptr) {
      diag::diagf("INPUT_SCOPE", "class=unknown reason=stale-entry");
      return S_OK;
    }
    entry_->input_scope = InputScopeClass::Unknown;
    ComRef<ITfProperty> property;
    ComRef<ITfRange> range;
    VARIANT value;
    VariantInit(&value);
    TF_SELECTION selection{};
    ULONG fetched = 0;
    if (FAILED(entry_->context->GetProperty(kGuidPropInputScope, property.out())) || !property ||
        FAILED(entry_->context->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &selection, &fetched)) ||
        fetched == 0 || selection.range == nullptr ||
        FAILED(selection.range->QueryInterface(IID_ITfRange,
                                               reinterpret_cast<void **>(range.out()))) ||
        FAILED(property->GetValue(ec, range.get(), &value))) {
      if (selection.range != nullptr)
        selection.range->Release();
      VariantClear(&value);
      return S_OK;
    }
    selection.range->Release();
    ComRef<ITfInputScope> scope;
    if (value.vt == VT_UNKNOWN && value.punkVal != nullptr)
      scope = qi<ITfInputScope>(value.punkVal, kIidTfInputScope);
    if (scope) {
      InputScope *values = nullptr;
      UINT count = 0;
      if (SUCCEEDED(scope->GetInputScopes(&values, &count))) {
        entry_->input_scope = InputScopeClass::Ordinary;
        for (UINT i = 0; i < count; ++i) {
          if (values[i] == IS_PASSWORD || values[i] == IS_PRIVATE ||
              values[i] == IS_NUMERIC_PASSWORD || values[i] == IS_NUMERIC_PIN ||
              values[i] == IS_ALPHANUMERIC_PIN || values[i] == IS_ALPHANUMERIC_PIN_SET) {
            entry_->input_scope = InputScopeClass::Sensitive;
            break;
          }
        }
      }
      if (values != nullptr)
        CoTaskMemFree(values);
    }
    VariantClear(&value);
    return S_OK;
  }

private:
  std::atomic<ULONG> refs_{1};
  std::shared_ptr<ContextEntry> entry_;
  std::uint64_t generation_;
};

void refresh_input_scope(TextService &service, ContextEntry &entry) {
  if (entry.context == nullptr || service.client_id() == TF_CLIENTID_NULL)
    return;
  auto hold = service.hold_entry(&entry);
  if (!hold) {
    entry.input_scope = InputScopeClass::Unknown;
    diag::diagf("INPUT_SCOPE", "class=unknown reason=entry-not-live");
    return;
  }
  auto *probe = new InputScopeProbe(std::move(hold), entry.generation);
  HRESULT inner = E_FAIL;
  // Admission consumes this result immediately. TF_ES_READ alone may queue
  // the edit session and leave the previous classification in place.
  const HRESULT outer = entry.context->RequestEditSession(service.client_id(), probe,
                                                          TF_ES_SYNC | TF_ES_READ, &inner);
  probe->Release();
  if (outer != S_OK || inner != S_OK) {
    entry.input_scope = InputScopeClass::Unknown;
    diag::diagf("INPUT_SCOPE", "class=unknown request=non-sync outer=0x%08lX inner=0x%08lX",
          static_cast<unsigned long>(outer), static_cast<unsigned long>(inner));
    return;
  }
  const char *classification = entry.input_scope == InputScopeClass::Sensitive  ? "sensitive"
                               : entry.input_scope == InputScopeClass::Ordinary ? "ordinary"
                                                                                : "unknown";
  diag::diagf("INPUT_SCOPE", "class=%s", classification);
}

// U6: the owner decided that a newly opened application window starts with Fusion
// open. The compartment write at Activate alone does not achieve that: the diagnostic
// log shows the thread compartment open at activation and closed at the first key of a
// new context, with no service-side write and no Deactivate in between (2026-10-19,
// fusion-tsf-2028.log). **Attribution is a hypothesis**: something re-initialises the
// compartment between activation and that first key (the application's context
// initialisation or Windows), and nothing in the current evidence separates the two.
//
// The minimal correction is to declare it open once per *new document manager* — the
// lifecycle event that actually corresponds to a new application window — and never
// from a key path. That is what makes a Ctrl+Space close before the first key
// effective: after the declaration for a window, this service never writes the
// compartment again for it.
bool TextService::declare_keyboard_open(const char *reason) {
  if (!thread_mgr_)
    return false;
  auto compartments = qi<ITfCompartmentMgr>(thread_mgr_.get(), IID_ITfCompartmentMgr);
  if (!compartments)
    return false;
  ComRef<ITfCompartment> compartment;
  if (FAILED(
          compartments->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, compartment.out())) ||
      !compartment) {
    diag::diagf("KEYBOARD_OPEN", "declared reason=%s unavailable=1", reason);
    return false;
  }
  const bool was_closed = !read_openclose(compartment.get()).value_or(false);
  if (was_closed) {
    VARIANT value;
    VariantInit(&value);
    value.vt = VT_I4;
    value.lVal = 1;
    // R52: the change sink is registered on this same compartment, so this is the write whose
    // notification the service may honestly call its own. The marker spans the call: TSF
    // delivers OnChange while it runs, and anything still in flight afterwards is not claimed.
    openclose_self_write_ = true;
    const HRESULT hr = compartment->SetValue(client_id_, &value);
    openclose_self_write_ = false;
    VariantClear(&value);
    if (FAILED(hr)) {
      diag::diagf("KEYBOARD_OPEN", "declared reason=%s set_failed=0x%08lX", reason,
            static_cast<unsigned long>(hr));
      return false;
    }
  }
  diag::diagf("KEYBOARD_OPEN", "declared reason=%s was_closed=%d", reason, was_closed ? 1 : 0);
  // The compartment reads open on both routes that reach here: it already did, or this call
  // just wrote it.
  return true;
}

void TextService::advise_openclose_sink() {
  if (openclose_sink_cookie_ != 0 || !thread_mgr_)
    return;
  auto compartments = qi<ITfCompartmentMgr>(thread_mgr_.get(), IID_ITfCompartmentMgr);
  if (!compartments) {
    diag::diagf("OPENCLOSE", "sink=unavailable reason=no-compartment-mgr");
    return;
  }
  if (FAILED(compartments->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE,
                                          openclose_compartment_.out())) ||
      !openclose_compartment_) {
    diag::diagf("OPENCLOSE", "sink=unavailable reason=no-compartment");
    return;
  }
  auto source = qi<ITfSource>(openclose_compartment_.get(), IID_ITfSource);
  if (!source) {
    diag::diagf("OPENCLOSE", "sink=unavailable reason=no-source");
    openclose_compartment_.reset();
    return;
  }
  auto *sink = new CompartmentSink(*this);
  DWORD cookie = 0;
  const HRESULT hr =
      source->AdviseSink(IID_ITfCompartmentEventSink, static_cast<IUnknown *>(sink), &cookie);
  // As with the layout sink: the registration holds its own reference, so unadvising is what
  // deletes the sink and this thread's creation reference is dropped either way.
  sink->Release();
  if (FAILED(hr) || cookie == 0) {
    diag::diagf("OPENCLOSE", "sink=unavailable reason=advise-failed hr=0x%08lX",
          static_cast<unsigned long>(hr));
    openclose_compartment_.reset();
    return;
  }
  openclose_sink_cookie_ = cookie;
  // Seed what the compartment says now, so the first change this activation sees can name the
  // state it changed from instead of reporting `old=unknown`.
  if (const auto state = read_openclose(openclose_compartment_.get()))
    openclose_state_ = *state ? 1 : 0;
}

void TextService::unadvise_openclose_sink() {
  if (openclose_sink_cookie_ != 0 && openclose_compartment_) {
    if (auto source = openclose_compartment_.as<ITfSource>(IID_ITfSource))
      source->UnadviseSink(openclose_sink_cookie_);
  }
  openclose_sink_cookie_ = 0;
  openclose_compartment_.reset();
  openclose_state_ = -1;
  openclose_self_write_ = false;
}

bool TextService::take_openclose_self_write() { return openclose_self_write_.exchange(false); }

void TextService::note_openclose_change() {
  // The value is read back because `OnChange` carries only the compartment's GUID. A
  // compartment that would not say is still a notification, and the line reports it as unknown
  // rather than inventing a state.
  const auto state =
      read_openclose(openclose_compartment_ ? openclose_compartment_.get() : nullptr);
  const int previous = openclose_state_.load();
  openclose_state_ = state ? (*state ? 1 : 0) : -1;
  const char *old_state = previous < 0 ? "unknown" : (previous == 0 ? "closed" : "open");
  const char *new_state = !state ? "unknown" : (*state ? "open" : "closed");
  // No cid on this line: GUID_COMPARTMENT_KEYBOARD_OPENCLOSE is a *thread* compartment, so the
  // identity that owns it is the thread, which every log line already carries as `tid=`.
  diag::diagf("OPENCLOSE", "old=%s new=%s source=%s", old_state, new_state,
        take_openclose_self_write() ? "self" : "other");
}

bool TextService::release_admissible(ContextEntry &entry, const KeyAction &action) {
  // One predicate for both callbacks. T's answer decides whether K is reached at all: an
  // application that honours only the test callback drops a key-up T declines, so the two
  // must not be able to disagree — a release T claimed and K refused would leave the
  // application's modifier stuck down.
  //
  // The semantic half answers the routing and resource questions (`routes_release`, the
  // ledger, the pass barrier); this half adds the Windows hard policy and the work this
  // context still owes the document. A release that arrives while that work is unresolved is
  // dropped rather than settled out of order, exactly as before — it is only the *answer*
  // that is now shared with T.
  return entry.semantic.release_admissible(action) && hard_policy_allows(entry) &&
         !entry.cleanup.pending() && entry.semantic.pending().empty();
}

bool TextService::hard_policy_allows(ContextEntry &entry) {
  // Minimal Windows hard policy (D072 §10): keyboard open/close on the thread
  // manager, keyboard-disabled and empty-context on the context. A
  // failed read does not fabricate a policy verdict (treated as allowed and
  // logged); the backend can never override this gate.
  if (thread_mgr_) {
    auto compartments = qi<ITfCompartmentMgr>(thread_mgr_.get(), IID_ITfCompartmentMgr);
    if (compartments) {
      ComRef<ITfCompartment> compartment;
      if (SUCCEEDED(compartments->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE,
                                                 compartment.out())) &&
          compartment) {
        // An unreadable compartment is not a policy verdict: only a compartment that does say
        // "closed" blocks the key, exactly as before this reading was shared with the sink.
        if (const auto state = read_openclose(compartment.get()); state && !*state) {
          diag::diagf("HARD_POLICY", "openclose=closed");
          return false;
        }
      }
    }
  }
  refresh_input_scope(*this, entry);
  if (entry.input_scope == InputScopeClass::Sensitive) {
    diag::diagf("SENSITIVE_SCOPE", "admission=blocked");
    return false;
  }
  if (entry.context != nullptr) {
    auto compartments = qi<ITfCompartmentMgr>(entry.context, IID_ITfCompartmentMgr);
    if (compartments) {
      for (const GUID &guid : {GUID_COMPARTMENT_KEYBOARD_DISABLED, GUID_COMPARTMENT_EMPTYCONTEXT}) {
        ComRef<ITfCompartment> compartment;
        if (SUCCEEDED(compartments->GetCompartment(guid, compartment.out())) && compartment) {
          VARIANT value;
          VariantInit(&value);
          if (SUCCEEDED(compartment->GetValue(&value))) {
            const bool blocked = (value.vt == VT_I4 && value.lVal != 0) ||
                                 (value.vt == VT_UI4 && value.uintVal != 0) ||
                                 (value.vt == VT_BOOL && value.boolVal != VARIANT_FALSE);
            VariantClear(&value);
            if (blocked) {
              diag::diagf("HARD_POLICY", "guid-blocked");
              return false;
            }
          }
        }
      }
    }
  }
  return true;
}

fusion::EditResult TextService::apply_state_text(ContextEntry &entry, TfEditCookie ec,
                                                 const std::wstring &text, bool &mutated,
                                                 const PreeditPresentation *presentation) {
  mutated = false;
  if (entry.composition == nullptr) {
    if (text.empty()) {
      // Trivially satisfied: an empty preedit with no composition mutates nothing.
      return observed_edit(true, false);
    }
    auto composition_mgr = qi<ITfContextComposition>(entry.context, IID_ITfContextComposition);
    if (!composition_mgr) {
      diag::diagf("STATE_REFUSED", "reason=no-context-composition");
      return observed_edit(false, false);
    }
    TF_SELECTION selection{};
    ULONG fetched = 0;
    if (FAILED(entry.context->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &selection, &fetched)) ||
        fetched == 0 || selection.range == nullptr) {
      diag::diagf("STATE_REFUSED", "reason=no-selection");
      return observed_edit(false, false);
    }
    // GetSelection addrefs the range; the ComRef takes over that reference.
    ComRef<ITfRange> anchor(selection.range);
    // R50: the range goes to StartComposition exactly as selected, not collapsed to its
    // start. A composition that spans the selection is what makes the first SetText
    // replace the selected text; a collapsed range composes *after* it and leaves the
    // selection in the document. An empty selection is the same range either way.
    ITfComposition *composition = nullptr;
    if (FAILED(composition_mgr->StartComposition(
            ec, anchor.get(), static_cast<ITfCompositionSink *>(this), &composition)) ||
        composition == nullptr) {
      diag::diagf("STATE_REFUSED", "reason=start-composition");
      return observed_edit(false, false);
    }
    entry.composition = composition;
    diag::diagf("COMPOSITION_START", "cid=%" PRIu64, entry.semantic.context_id());
  }
  ITfRange *range = nullptr;
  if (FAILED(entry.composition->GetRange(&range)) || range == nullptr) {
    diag::diagf("STATE_REFUSED", "reason=no-range");
    return observed_edit(false, false);
  }
  ComRef<ITfRange> composition_range(range);
  if (FAILED(composition_range->SetText(ec, 0, text.c_str(), static_cast<LONG>(text.size())))) {
    // A failed write call is a known no-mutation; the queued work may be retried.
    diag::diagf("STATE_REFUSED", "reason=settext");
    return observed_edit(false, false);
  }
  mutated = true;
  std::wstring readback(text.size() + 1, L'\0');
  ULONG length = 0;
  if (FAILED(composition_range->GetText(ec, 0, readback.data(), static_cast<ULONG>(text.size()),
                                        &length)) ||
      length != text.size() || readback.compare(0, length, text) != 0) {
    host_modified("STATE_HOST_MODIFIED", entry.semantic.context_id(), "readback", length,
                  text.size());
    return observed_edit(true, false);
  }
  if (presentation != nullptr && !text.empty() &&
      !apply_display_attributes(entry.context, composition_range.get(), ec, *presentation,
                                display_atoms_)) {
    // Presentation only: the composition text itself is applied and read back.
    diag::diagf("DISPLAY_ATTRIBUTE", "apply-failed ranges=%zu", presentation->ranges.size());
  }
  // The caret is part of the Fcitx preedit contract (engine byte cursor, mapped
  // to UTF-16 by layout_preedit); a hidden or absent cursor keeps it at the end.
  const bool caret_placed = presentation != nullptr && presentation->caret
                                ? place_caret_in_composition(entry.context, composition_range.get(),
                                                             ec, *presentation->caret)
                                : move_caret(entry.context, composition_range.get(), ec);
  if (!caret_placed) {
    host_modified("STATE_HOST_MODIFIED", entry.semantic.context_id(), "caret", length, text.size());
    return observed_edit(true, false);
  }
  // Ending an empty composition can fail while the text write already succeeded;
  // unlike readback this leaves a composition possibly open, so it stays uncertain.
  if (text.empty() && !end_composition(entry, ec)) {
    return observed_edit(true, true);
  }
  return observed_edit(true, false);
}

fusion::EditResult TextService::apply_effect_text(ContextEntry &entry, TfEditCookie ec,
                                                  const std::wstring &text, bool &mutated) {
  mutated = false;
  if (entry.composition != nullptr) {
    ITfRange *range = nullptr;
    if (FAILED(entry.composition->GetRange(&range)) || range == nullptr) {
      diag::diagf("EFFECT_REFUSED", "reason=no-range");
      return observed_edit(false, false);
    }
    ComRef<ITfRange> composition_range(range);
    if (FAILED(composition_range->SetText(ec, 0, text.c_str(), static_cast<LONG>(text.size())))) {
      diag::diagf("EFFECT_REFUSED", "reason=settext");
      return observed_edit(false, false);
    }
    mutated = true;
    std::wstring readback(text.size() + 1, L'\0');
    ULONG length = 0;
    if (FAILED(composition_range->GetText(ec, 0, readback.data(), static_cast<ULONG>(text.size()),
                                          &length)) ||
        length != text.size() || readback.compare(0, length, text) != 0) {
      host_modified("EFFECT_HOST_MODIFIED", entry.semantic.context_id(), "readback", length,
                    text.size());
      return observed_edit(true, false);
    }
    // Committed text keeps no composition styling (presentation only).
    if (!clear_display_attributes(entry.context, composition_range.get(), ec))
      diag::diagf("DISPLAY_ATTRIBUTE", "clear-failed");
    if (!move_caret(entry.context, composition_range.get(), ec)) {
      host_modified("EFFECT_HOST_MODIFIED", entry.semantic.context_id(), "caret", length,
                    text.size());
      return observed_edit(true, false);
    }
    if (!end_composition(entry, ec)) {
      return observed_edit(true, true);
    }
    diag::diagf("EFFECT_APPLIED", "via=composition len=%zu", text.size());
    return observed_edit(true, false);
  }
  auto insertion = qi<ITfInsertAtSelection>(entry.context, IID_ITfInsertAtSelection);
  if (!insertion) {
    diag::diagf("EFFECT_REFUSED", "reason=no-insert-at-selection");
    return observed_edit(false, false);
  }
  ITfRange *inserted = nullptr;
  if (FAILED(insertion->InsertTextAtSelection(ec, 0, text.c_str(), static_cast<LONG>(text.size()),
                                              &inserted))) {
    diag::diagf("EFFECT_REFUSED", "reason=insert");
    return observed_edit(false, false);
  }
  mutated = true;
  ComRef<ITfRange> inserted_range(inserted);
  if (!inserted_range) {
    host_modified("EFFECT_HOST_MODIFIED", entry.semantic.context_id(), "no-range", 0, text.size());
    return observed_edit(true, false);
  }
  std::wstring readback(text.size() + 1, L'\0');
  ULONG length = 0;
  if (FAILED(inserted_range->GetText(ec, 0, readback.data(), static_cast<ULONG>(text.size()),
                                     &length)) ||
      length != text.size() || readback.compare(0, length, text) != 0) {
    host_modified("EFFECT_HOST_MODIFIED", entry.semantic.context_id(), "readback", length,
                  text.size());
    return observed_edit(true, false);
  }
  if (!move_caret(entry.context, inserted_range.get(), ec)) {
    host_modified("EFFECT_HOST_MODIFIED", entry.semantic.context_id(), "caret", length, text.size());
    return observed_edit(true, false);
  }
  diag::diagf("EFFECT_APPLIED", "via=insert len=%zu", text.size());
  return observed_edit(true, false);
}

bool TextService::end_composition(ContextEntry &entry, TfEditCookie ec) {
  if (entry.composition == nullptr) {
    return true;
  }
  ComRef<ITfComposition> ending(entry.composition);
  ending->AddRef();
  const auto identity = qi<IUnknown>(ending.get(), IID_IUnknown);
  if (!identity || entry.self_end.identity)
    return false;
  entry.self_end = SelfEnd{entry.generation, identity.get()};
  const HRESULT hr = ending->EndComposition(ec);
  entry.self_end = {};
  if (FAILED(hr)) {
    diag::diagf("COMPOSITION_END_FAILED", "hr=0x%08lX", static_cast<unsigned long>(hr));
    return false;
  }
  if (entry.composition == ending.get()) {
    entry.composition->Release();
    entry.composition = nullptr;
  }
  diag::diagf("COMPOSITION_END", "cid=%" PRIu64, entry.semantic.context_id());
  return true;
}

bool TextService::clear_composition_text(ContextEntry &entry, TfEditCookie ec) {
  if (entry.composition == nullptr)
    return true;
  ComRef<ITfRange> range;
  if (FAILED(entry.composition->GetRange(range.out())) || !range ||
      FAILED(range->SetText(ec, 0, L"", 0)))
    return false;
  wchar_t readback = 0;
  ULONG length = 0;
  return SUCCEEDED(range->GetText(ec, 0, &readback, 1, &length)) && length == 0;
}

bool TextService::request_sync_session(ContextEntry &entry, ITfEditSession *session, HRESULT &outer,
                                       HRESULT &inner) {
  inner = E_FAIL;
  outer =
      entry.context->RequestEditSession(client_id_, session, TF_ES_SYNC | TF_ES_READWRITE, &inner);
  diag::diagf("SYNC_REQUEST", "outer=0x%08lX inner=0x%08lX", static_cast<unsigned long>(outer),
        static_cast<unsigned long>(inner));
  return SUCCEEDED(outer) && SUCCEEDED(inner);
}

void TextService::schedule_async_pump(ContextEntry &entry) {
  if (entry.async_in_flight || entry.semantic.pending().empty() || entry.context == nullptr) {
    return;
  }
  // Ownership: the session starts with refcount 1; TSF adds its own reference
  // for the async queue, our Release drops the creation reference.
  auto *session = new AsyncPumpSession(*this, entry, entry.generation);
  HRESULT inner = E_FAIL;
  const HRESULT outer =
      entry.context->RequestEditSession(client_id_, session, TF_ES_ASYNC | TF_ES_READWRITE, &inner);
  session->Release();
  if (async_admitted(outer, inner)) {
    entry.async_in_flight = true;
    diag::diagf("ASYNC_ADMITTED", "outer=0x%08lX inner=0x%08lX queue=%zu",
          static_cast<unsigned long>(outer), static_cast<unsigned long>(inner),
          entry.semantic.pending().size());
  } else {
    diag::diagf("ASYNC_REFUSED", "outer=0x%08lX inner=0x%08lX", static_cast<unsigned long>(outer),
          static_cast<unsigned long>(inner));
  }
}

void TextService::note_async_done(ContextEntry &entry, bool progress) {
  entry.async_in_flight = false;
  if (progress && !entry.semantic.pending().empty()) {
    schedule_async_pump(entry);
  }
}

// ---------------------------------------------------------------------------
// Key routing
// ---------------------------------------------------------------------------

std::size_t TextService::apply_frontend(ContextEntry &entry, TfEditCookie ec) {
  std::size_t applied = 0;
  // The callback bound also bounds one execution opportunity. Stop at the first
  // refusal/uncertainty: later callbacks must never overtake it.
  for (unsigned count = 0; count < frontend_operation_bound && !entry.semantic.pending().empty();
       ++count) {
    const PendingWork work = entry.semantic.pending().front();
    bool mutated = false;
    EditResult observed;
    if (work.kind == Kind::Effect) {
      auto ticket = entry.semantic.open_effect(work.key);
      if (!ticket)
        break;
      observed = apply_effect_text(entry, ec, widen(work.text), mutated);
      entry.semantic.settle_effect(*ticket, observed);
    } else {
      if (!entry.semantic.state_applicable(work.key))
        break;
      std::optional<PreeditPresentation> presentation;
      if (work.preedit)
        presentation = layout_preedit(work.text, *work.preedit);
      observed = apply_state_text(entry, ec, widen(work.text), mutated,
                                  presentation ? &*presentation : nullptr);
      entry.semantic.settle_front_state(work.key, observed);
    }
    if (GetEnvironmentVariableW(L"FUSION_TSF_FRONTEND_TRACE", nullptr, 0))
      diag::diagf("FRONTEND_SETTLE", "seq=%" PRIu64 " observed=%d mutated=%d", work.key.sequence,
            static_cast<int>(observed), mutated ? 1 : 0);
    if (observed != EditResult::AppliedReadback)
      break;
    ++applied;
  }
  return applied;
}

void TextService::settle_frontend_work(ContextEntry &entry, const SemanticDecision &decision,
                                       BOOL *pfEaten, const KeyAction *action) {
  for (const auto &work : decision.frontend) {
    if (GetEnvironmentVariableW(L"FUSION_TSF_FRONTEND_TRACE", nullptr, 0))
      diag::diagf("FRONTEND_OP", "stimulus=%" PRIu64 " seq=%" PRIu64 " type=%d text=%s",
            decision.stimulus_id, work.key.sequence, static_cast<int>(work.operation.type),
            work.operation.text.c_str());
    if (work.operation.type == BackendOperation::Type::CommitText)
      entry.semantic.enqueue_effect(work.key, work.operation.text);
    else
      entry.semantic.enqueue_state(work.key, work.operation.text, work.operation.preedit);
  }
  if (!entry.semantic.pending().empty()) {
    auto *session = new FrontendEditSession(*this, entry);
    HRESULT outer = E_FAIL, inner = E_FAIL;
    request_sync_session(entry, session, outer, inner);
    session->Release();
    schedule_async_pump(entry);
  }
  if (decision.forward) {
    // Only the original physical key passes naturally, after its preceding
    // callbacks and prior effects have actually settled. A candidate action never
    // forwards (the engine consumed it), so the click path has no pfEaten to set.
    if (pfEaten == nullptr)
      return;
    if (entry.semantic.pending().empty() && entry.semantic.finish_pass()) {
      *pfEaten = FALSE;
    } else {
      if (action != nullptr) {
        const auto outcome = entry.recovery.on_blocked(
            entry.semantic, *action, recovery_block_reason(entry), recovery_log,
            [&](const KeyAction &held) { return replay_key(entry, held); },
            [&](char32_t ch) { write_forwarded_character(entry, ch); },
            [&] { entry.cleanup.reconciled(); });
        if (outcome == KeyRecovery::RecoveryOutcome::Held) {
          *pfEaten = TRUE;
          entry.semantic.retire_terminals();
          return;
        }
      }
      if (entry.semantic.pending().empty() && entry.semantic.finish_pass())
        *pfEaten = FALSE;
      else if (entry.recovery.cancel_current_key(entry.semantic, recovery_log))
        *pfEaten = TRUE;
    }
  } else if (pfEaten != nullptr) {
    *pfEaten = TRUE;
  }
  entry.semantic.retire_terminals();
}

bool TextService::request_readonly_sync(ContextEntry &entry, ITfEditSession *session,
                                        HRESULT &outer, HRESULT &inner) {
  inner = E_FAIL;
  outer =
      entry.context->RequestEditSession(client_id_, session, TF_ES_SYNC | TF_ES_READWRITE, &inner);
  diag::diagf("SYNC_READ", "outer=0x%08lX inner=0x%08lX", static_cast<unsigned long>(outer),
        static_cast<unsigned long>(inner));
  return SUCCEEDED(outer) && SUCCEEDED(inner);
}

void TextService::hide_candidate_page(ContextEntry &entry) {
  // One door, so no caller can hide a page and leave the entry looking like a page still
  // waiting for its anchor: `sync_candidate_view`'s no-anchor path is the only place the
  // flag is set, and it sets it from a creation that just succeeded.
  // `layout_reprobe_pending` is deliberately not cleared here. It records an async edit
  // session TSF still owes this context, not a popup state, and only that session's own run
  // or `release_layout_sink` may settle it; clearing it on a hide would let a burst of
  // notifications queue a second session behind the first, which is the pile-up the flag
  // exists to prevent. It buys nothing either: the session that does run reads the same
  // predicate and posts nothing for a page that is neither on screen nor deferred.
  hide_candidate_popup(entry.candidates.get(), entry.candidate_page_deferred);
}

void TextService::flush_backend_reset(ContextEntry &entry, ResetSource source) {
  const ResetFlush flush = entry.semantic.flush_backend_reset(source);
  // One line per reset that ran outside the key path, and only when one ran: an arrival for an
  // intent another boundary already settled issues nothing and prints nothing, so the log counts
  // resets rather than chances a reset was asked for. It carries no key, no text and no engine
  // state — the reason names the boundary, `ok` is the Host's answer.
  if (flush.issued && reset_is_deferred(source))
    diag::diagf("BACKEND_RESET", "reason=%s cid=%" PRIu64 " ok=%d", reset_source_name(source),
          entry.semantic.context_id(), flush.ok ? 1 : 0);
}

bool TextService::register_deferred_reset_class() {
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = TextService::deferred_reset_proc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = kDeferredResetClassName;
  return RegisterClassExW(&wc) != 0;
}

LRESULT CALLBACK TextService::deferred_reset_proc(HWND hwnd, UINT message, WPARAM wparam,
                                                  LPARAM lparam) {
  auto *service = reinterpret_cast<TextService *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (message == deferred_reset_message && service != nullptr) {
    service->drain_deferred_resets();
    return 0;
  }
  // WM_NCDESTROY is the point after which nothing may name this service any more; the window is
  // destroyed with the activation, and clearing the pointer makes any later message inert.
  if (message == WM_NCDESTROY)
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
  return DefWindowProcW(hwnd, message, wparam, lparam);
}

bool TextService::ensure_deferred_reset_window() {
  if (deferred_reset_window_ != nullptr)
    return true;
  // Registered exactly once per process, the way the candidate window class is: a second
  // RegisterClassExW for the same name would fail, so it is never attempted.
  static const bool registered = register_deferred_reset_class();
  if (!registered) {
    diag::diagf("BACKEND_RESET", "window=class-unavailable deferred=unavailable");
    return false;
  }
  // HWND_MESSAGE: a message-only window, so it has no surface, no z-order and nothing to place
  // — it exists to give this thread's queue one thing to deliver the wake-up to. Created on the
  // thread that arms it, which is the thread TSF calls this service back on.
  const HWND window = CreateWindowExW(0, kDeferredResetClassName, L"Fusion", WS_POPUP, 0, 0, 0, 0,
                                      HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
  if (window == nullptr) {
    diag::diagf("BACKEND_RESET", "window=create-failed win32=%lu deferred=unavailable",
          static_cast<unsigned long>(GetLastError()));
    return false;
  }
  SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
  deferred_reset_window_ = window;
  return true;
}

void TextService::close_deferred_reset_window() {
  // Dropping the queued intents and the window are one step: the entries they name are released
  // with the queue, so nothing can hold a context alive after its teardown door has run, and a
  // wake-up that arrives afterwards has no window to be delivered to. DestroyWindow runs
  // WM_NCDESTROY synchronously, which is what clears this service out of the window's USERDATA.
  deferred_resets_.take_all();
  if (deferred_reset_window_ == nullptr)
    return;
  DestroyWindow(deferred_reset_window_);
  deferred_reset_window_ = nullptr;
}

bool TextService::post_deferred_reset_wakeup() {
  const bool delivered =
      ensure_deferred_reset_window() &&
      PostMessageW(deferred_reset_window_, deferred_reset_message, 0, 0) != FALSE;
  if (!delivered) {
    if (deferred_reset_window_ != nullptr)
      diag::diagf("BACKEND_RESET", "post-failed win32=%lu", static_cast<unsigned long>(GetLastError()));
    // The intents stay queued and the in-flight mark is released, so the next arm — of this
    // same entry or any other — posts again. Until it does, each entry still carries its own
    // intent, which is exactly the state the boundary doors read.
    deferred_resets_.cancel_in_flight();
  }
  return delivered;
}

void TextService::request_backend_reset(ContextEntry &entry, ResetSource source) {
  // Called with an edit cookie in hand, so nothing may be asked of the Host here: the call would
  // re-enter the document that is mid-callback and would hold the session open for the length of
  // a pipe round trip. Arm and hand the wake-up to this thread's message loop instead.
  if (!entry.semantic.backend_reset_pending())
    return; // nothing armed: the key path or a boundary already settled it
  if (!deferred_resets_.request(hold_entry(&entry), entry.generation, source))
    return; // a wake-up for this batch is already in flight
  (void)post_deferred_reset_wakeup();
}

void TextService::drain_deferred_resets() {
  const auto intents = deferred_resets_.take_all();
  if (intents.empty())
    return;
  if (handling_key_) {
    // A wake-up is not allowed to start a Host call in the middle of another key's ownership
    // handling, which is the one thing that can make a reset land between a claim and its
    // settlement. Put the batch back and let the loop deliver it again — and ask for the wake-up
    // this time, because a batch that is only re-queued has no message carrying it and would
    // otherwise sit until some other context happened to arm one.
    if (deferred_resets_.requeue(intents))
      (void)post_deferred_reset_wakeup();
    return;
  }
  for (const auto &intent : intents) {
    ContextEntry *entry = intent.item.get();
    if (entry == nullptr)
      continue;
    if (entry->generation != intent.generation) {
      // The entry this intent named was torn down and its generation moved; the teardown door
      // ran the reset (and unbound the Host context) on the way out, so there is nothing left
      // for this wake-up to do.
      diag::diagf("FENCE", "kind=deferred-reset stale-entry cid=%" PRIu64, entry->semantic.context_id());
      continue;
    }
    flush_backend_reset(*entry, intent.source);
  }
}

void TextService::sync_candidate_view(ContextEntry &entry) {
  if (!entry.semantic.real_frontend())
    return;
  const auto page = entry.semantic.displayed_page();
  if (!page) {
    // No displayed projection: an empty page (hide signal) or a fenced dispatch.
    hide_candidate_page(entry);
    diag::diagf("CANDIDATE_VIEW", "hidden reason=no-page cid=%" PRIu64, entry.semantic.context_id());
    return;
  }
  if (!entry.candidates)
    entry.candidates = std::make_unique<CandidateView>();
  // Resolve the caret and the owning application window through a read-only session, then
  // make and position the window. The owner has to be known before the window is created,
  // because Windows picks the relationship at creation (R49). UI calls belong outside the
  // edit session, so this is the order the session's results are used in.
  auto *session = new AnchorProbeSession(*this, entry);
  HRESULT outer = E_FAIL, inner = E_FAIL;
  request_readonly_sync(entry, session, outer, inner);
  session->Release();
  if (!entry.candidate_anchor_valid) {
    // The page existed but could not be placed, so it is hidden — after R46 only when this
    // context has no anchor to keep. The anchor probe line above names the failing stage;
    // this one records the consequence.
    diag::diagf("CANDIDATE_VIEW",
          "hidden reason=no-anchor deferred=1 cid=%" PRIu64, entry.semantic.context_id());
    hide_candidate_page(entry); // never show a page we cannot place near its text
    // A page deferred for want of an anchor is exactly the page a later layout change can
    // place: the store had not laid the text out yet, and it says so when it has. That
    // notification can only re-place a window that exists, and this page has never been
    // shown, so the popup is created here — hidden, under the owner the probe resolved —
    // and the flag the hide just cleared is what lets the notification path re-probe for it.
    // It is the one place a hide is followed by setting the flag again, and it is set from
    // the creation actually succeeding: a window that could not be created leaves the flag
    // clear, and the next key tries the whole path again.
    entry.candidate_page_deferred =
        entry.candidates->ensure_created(this, &entry, entry.generation, entry.candidate_owner,
                                         entry.candidate_owner_from_view);
    if (!entry.candidate_page_deferred)
      diag::diagf("CANDIDATE_VIEW", "create-failed cid=%" PRIu64, entry.semantic.context_id());
    return;
  }
  if (!entry.candidates->ensure_created(this, &entry, entry.generation, entry.candidate_owner,
                                        entry.candidate_owner_from_view)) {
    diag::diagf("CANDIDATE_VIEW", "create-failed cid=%" PRIu64, entry.semantic.context_id());
    return;
  }
  entry.candidates->show(*page, entry.candidate_anchor);
  entry.candidate_page_deferred = false;
  // The window has just measured itself, so it now knows how many rows fit. The next key
  // carries that number to the Host, which groups scroll pages by it.
  entry.semantic.set_window_rows(entry.candidates->row_capacity());
}

void TextService::advise_layout_sink(ContextEntry &entry) {
  if (entry.context == nullptr || entry.layout_sink_cookie != 0)
    return;
  auto source = qi<ITfSource>(entry.context, IID_ITfSource);
  if (!source)
    return;
  auto *sink = new LayoutSink(*this, entry);
  DWORD cookie = 0;
  const HRESULT hr =
      source->AdviseSink(IID_ITfTextLayoutSink, static_cast<IUnknown *>(sink), &cookie);
  // AdviseSink took its own reference for the registration, so this thread's creation
  // reference is no longer needed either way: the sink's lifetime is TSF's from here on, and
  // unadvising is what deletes it.
  sink->Release();
  if (FAILED(hr) || cookie == 0) {
    // Presentation support only. Without the sink an application that reports no layout
    // information still keeps the page at its last good anchor (R46); it is only not
    // re-probed when the layout finally arrives. No key path and no ownership decision
    // depends on this call succeeding.
    diag::diagf("LAYOUT_SINK", "advise-failed hr=0x%08lX cid=%" PRIu64, static_cast<unsigned long>(hr),
          entry.semantic.context_id());
    return;
  }
  entry.layout_sink_cookie = cookie;
}

void TextService::note_layout_change(void *entry, std::uint64_t generation) {
  ContextEntry *target = find_entry_alive(entry, generation);
  if (target == nullptr) {
    diag::diagf("FENCE", "kind=layout-change stale-entry gen=%" PRIu64, generation);
    return;
  }
  // A page on screen has its placement re-read; a page deferred for want of an anchor has
  // nothing on screen *because* that anchor was missing, and this notification is what can
  // supply it. Both cases have a window for the reposition message: the deferred page's
  // popup was created hidden at defer time for exactly this. A page hidden between the
  // projection and here is in neither case, and asks for no session at all.
  if (!target->semantic.real_frontend() || target->candidates == nullptr ||
      !target->semantic.displayed_page() ||
      !popup_may_be_placed(target->candidates->visible(), target->candidate_page_deferred))
    return;
  if (target->layout_reprobe_pending || target->context == nullptr)
    return;
  auto *session = new LayoutReprobeSession(*this, *target);
  HRESULT inner = E_FAIL;
  const HRESULT outer =
      target->context->RequestEditSession(client_id_, session, TF_ES_ASYNC | TF_ES_READ, &inner);
  session->Release();
  if (async_admitted(outer, inner)) {
    target->layout_reprobe_pending = true;
    diag::diagf("LAYOUT_CHANGE", "reprobe=admitted cid=%" PRIu64, target->semantic.context_id());
  } else {
    diag::diagf("LAYOUT_CHANGE", "reprobe=refused outer=0x%08lX inner=0x%08lX cid=%" PRIu64,
          static_cast<unsigned long>(outer), static_cast<unsigned long>(inner),
          target->semantic.context_id());
  }
}

void TextService::place_candidate_from_anchor(void *entry, std::uint64_t generation) {
  ContextEntry *target = find_entry_alive(entry, generation);
  if (target == nullptr) {
    diag::diagf("FENCE", "kind=reposition stale-entry gen=%" PRIu64, generation);
    return;
  }
  if (target->candidates == nullptr)
    return;
  // What the page was when the request was made says nothing about what it is now. The
  // popup may have been hidden since — focus moved, the context was torn down, the
  // composition ended — and every one of those hides is a decision of its own. Re-showing
  // here would put the old context's owned, topmost window above the application the user
  // is in now, where they could click it; so the delivery reads the window and the flag,
  // and refuses when neither says this page is still being presented.
  const std::optional<CandidatePage> &page = target->semantic.displayed_page();
  place_candidate_popup(*target->candidates, target->candidate_page_deferred,
                        target->candidate_anchor_valid, page ? &*page : nullptr,
                        target->candidate_anchor, target->semantic.context_id());
}

void TextService::on_candidate_hit(void *entry, std::uint64_t generation, CandidateAction action,
                                   std::int32_t index) {
  ContextEntry *target = find_entry_alive(entry, generation);
  if (target == nullptr) {
    diag::diagf("FENCE", "kind=candidate stale-entry gen=%" PRIu64, generation);
    return;
  }
  if (handling_key_) {
    // Serialized on the UI thread, but a candidate action is never nested in a
    // key dispatch; refuse rather than re-enter ownership handling.
    diag::diagf("CANDIDATE_REENTRANT", "index=%d", static_cast<int>(index));
    return;
  }
  auto lifetime_guard = hold_entry(target);
  handling_key_ = true;
  const SemanticDecision decision = target->semantic.begin_candidate_action(action, index);
  diag::diagf("CANDIDATE_ACTION", "action=%d index=%d route=%s eaten=%d", static_cast<int>(action),
        static_cast<int>(index), route_name(decision.route), decision.eaten ? 1 : 0);
  if (decision.route != SemanticDecision::Route::FailOpen)
    settle_frontend_work(*target, decision, nullptr, nullptr);
  sync_candidate_view(*target);
  handling_key_ = false;
}

void TextService::drain_frontend_work(ContextEntry &entry) {
  auto *session = new FrontendEditSession(*this, entry);
  HRESULT outer = E_FAIL, inner = E_FAIL;
  request_sync_session(entry, session, outer, inner);
  session->Release();
  schedule_async_pump(entry);
}

void TextService::drain_effect_work(ContextEntry &entry, const PendingWork &work) {
  // D072 §7.2 drain-before-PASS: one synchronous opportunity, then the bounded
  // fallback queue. The decision to drain and the PASS fence stay in KeyRecovery.
  diag::diagf("DRAIN", "key.seq=%" PRIu64, work.key.sequence);
  auto *session =
      new EffectEditSession(*this, entry, entry.generation, work.key, widen(work.text));
  HRESULT outer = E_FAIL;
  HRESULT inner = E_FAIL;
  const bool executed = request_sync_session(entry, session, outer, inner);
  session->Release();
  if (!executed) {
    diag::diagf("DRAIN_REFUSED", "outer=0x%08lX inner=0x%08lX", static_cast<unsigned long>(outer),
                static_cast<unsigned long>(inner));
    schedule_async_pump(entry);
  }
}

bool TextService::reject_cleanup_work(ContextEntry &entry) {
  // Projection cleanup only; never a semantic materializer.
  if (entry.composition != nullptr)
    handle_reject_cleanup(entry);
  return entry.cleanup.pending();
}

KeyRecovery::BlockReason TextService::recovery_block_reason(const ContextEntry &entry) {
  if (entry.cleanup.pending())
    return KeyRecovery::BlockReason::Cleanup;
  return entry.semantic.pass_probe() == fusion::Pass::RecoveryRequired
             ? KeyRecovery::BlockReason::Uncertain
             : KeyRecovery::BlockReason::Drain;
}

bool TextService::replay_key(ContextEntry &entry, const KeyAction &action) {
  BOOL eaten = FALSE;
  dispatch_key_action(entry, action, &eaten, hard_policy_allows(entry), nullptr);
  return eaten != FALSE;
}

void TextService::write_forwarded_character(ContextEntry &entry, char32_t character) {
  std::wstring text;
  if (character <= 0xffff) {
    text.push_back(static_cast<wchar_t>(character));
  } else {
    const auto value = character - 0x10000u;
    text.push_back(static_cast<wchar_t>(0xd800u + (value >> 10)));
    text.push_back(static_cast<wchar_t>(0xdc00u + (value & 0x3ffu)));
  }
  // The same effect edit session the key path uses, with a Core-owned intent;
  // no new key-to-character mapping and no synthetic physical key event.
  auto key = entry.semantic.core().own(fusion::Kind::Effect, true);
  if (!key ||
      entry.semantic.core().propose_effect(*key, entry.semantic.core().consumed_state()) !=
          fusion::Result::Accepted) {
    diag::diagf("FORWARDED_WRITE_REFUSED", "reason=admission len=%zu", text.size());
    return;
  }
  auto *session =
      new EffectEditSession(*this, entry, entry.generation, *key, text);
  HRESULT outer = E_FAIL, inner = E_FAIL;
  const bool executed = request_sync_session(entry, session, outer, inner);
  session->Release();
  if (!executed) {
    entry.semantic.enqueue_effect(*key, narrow(text));
    schedule_async_pump(entry);
    diag::diagf("FORWARDED_WRITE_ASYNC", "len=%zu", text.size());
    return;
  }
  diag::diagf("FORWARDED_WRITE", "len=%zu", text.size());
}

void TextService::handle_owned_state(ContextEntry &entry, const SemanticDecision &decision) {
  if (!entry.semantic.pending().empty()) {
    entry.semantic.enqueue_state(*decision.key, decision.text);
    schedule_async_pump(entry);
    return;
  }
  auto *session =
      new StateEditSession(*this, entry, entry.generation, *decision.key, widen(decision.text));
  HRESULT outer = E_FAIL;
  HRESULT inner = E_FAIL;
  const bool executed = request_sync_session(entry, session, outer, inner);
  session->Release();
  if (!executed) {
    // Never fake synchronous success: queue the owned key for async execution.
    entry.semantic.enqueue_state(*decision.key, decision.text);
    schedule_async_pump(entry);
    diag::diagf("STATE_ASYNC_FALLBACK", "key.seq=%" PRIu64, decision.key->sequence);
  }
}

void TextService::handle_owned_effect(ContextEntry &entry, const SemanticDecision &decision) {
  const fusion::Result proposed = entry.semantic.propose_effect(*decision.key);
  diag::diagf("HOST_COMMIT", "key.seq=%" PRIu64 " settled=%d", decision.key->sequence,
        static_cast<int>(proposed));
  if (proposed != fusion::Result::Accepted) {
    // Ownership already taken: settle explicitly rather than pretend.
    const fusion::Result cancelled = entry.semantic.host().cancel(*decision.key);
    diag::diagf("EFFECT_CANCELLED", "key.seq=%" PRIu64 " settled=%d", decision.key->sequence,
          static_cast<int>(cancelled));
    return;
  }
  auto *session =
      new EffectEditSession(*this, entry, entry.generation, *decision.key, widen(decision.text));
  HRESULT outer = E_FAIL;
  HRESULT inner = E_FAIL;
  const bool executed = request_sync_session(entry, session, outer, inner);
  session->Release();
  if (!executed) {
    entry.semantic.enqueue_effect(*decision.key, decision.text);
    schedule_async_pump(entry);
    diag::diagf("EFFECT_ASYNC_FALLBACK", "key.seq=%" PRIu64, decision.key->sequence);
  }
}

void TextService::handle_reject_cleanup(ContextEntry &entry) {
  if (entry.composition == nullptr)
    return;
  if (!entry.cleanup.pending()) {
    entry.cleanup_identity = qi<IUnknown>(entry.composition, IID_IUnknown);
    if (!entry.cleanup_identity)
      return;
    entry.cleanup.retain(entry.generation, entry.cleanup_identity.get());
  }
  if (!entry.cleanup.request())
    return;
  const auto serial = entry.cleanup.serial();
  auto *session = new CleanupEditSession(*this, entry, entry.generation);
  HRESULT outer = E_FAIL, inner = E_FAIL;
  const bool executed = request_sync_session(entry, session, outer, inner);
  session->Release();
  if (!executed) {
    entry.cleanup.refused(serial);
    diag::diagf("CLEANUP_DEFERRED", "outer=0x%08lX inner=0x%08lX", static_cast<unsigned long>(outer),
          static_cast<unsigned long>(inner));
    schedule_cleanup(entry);
  }
}

void TextService::schedule_cleanup(ContextEntry &entry) {
  if (!entry.cleanup.request())
    return;
  const auto serial = entry.cleanup.serial();
  auto *session = new CleanupEditSession(*this, entry, entry.generation);
  HRESULT inner = E_FAIL;
  const HRESULT outer =
      entry.context->RequestEditSession(client_id_, session, TF_ES_ASYNC | TF_ES_READWRITE, &inner);
  session->Release();
  if (!async_admitted(outer, inner))
    entry.cleanup.refused(serial); // intent remains; next real key provides another opportunity
  diag::diagf("CLEANUP_ASYNC_REQUEST", "outer=0x%08lX inner=0x%08lX", static_cast<unsigned long>(outer),
        static_cast<unsigned long>(inner));
}

} // namespace fusion::tsf
