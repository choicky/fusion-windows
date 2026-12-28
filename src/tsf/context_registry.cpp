#include "tsf/context_registry.hpp"

#include "tsf/diag.hpp"
#include "tsf/key_sample.hpp"
#include "tsf/lifecycle.hpp"
#include "tsf/observation.hpp"

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <utility>

namespace fusion::tsf {

namespace {

constexpr std::size_t kLedgerCapacity = 64; // Per-entry owned-key ledger, before the recovery slot.
// Fcitx keeps per-field state such as Chinese/English. This bounds how many recently
// used fields keep that state in addition to the focused top context.
constexpr std::size_t kRecentContextLimit = 8;
// Dirty entries can exceed the retention limit. This per-TIP ceiling is the safety
// stop, while Fcitx's context_bound is shared by every client of a Host process.
constexpr std::size_t kContextHardLimit = 64;

// Failed enumeration does not establish absence. A successful empty enumeration,
// or a complete enumeration with no matching COM identity, does.
bool detached(const ContextEntry &entry) {
  ComRef<ITfDocumentMgr> document;
  if (!entry.context || FAILED(entry.context->GetDocumentMgr(document.out())) || !document)
    return true;
  ComRef<IEnumTfContexts> contexts;
  if (FAILED(document->EnumContexts(contexts.out())) || !contexts)
    return false;
  while (true) {
    ComRef<ITfContext> member;
    ULONG fetched = 0;
    const HRESULT result = contexts->Next(1, member.out(), &fetched);
    if (FAILED(result))
      return false;
    if (fetched == 0)
      return result == S_FALSE;
    const auto identity = qi<IUnknown>(member.get(), IID_IUnknown);
    if (!identity || identity.get() == entry.identity.get())
      return false;
  }
}

struct EvictionBlockers {
  std::size_t records = 0;
  std::size_t audit = 0;
  std::size_t pending = 0;
  std::size_t composition = 0;
  std::size_t cleanup = 0;
};

bool clean_for_eviction(ContextEntry &entry, EvictionBlockers &blockers) {
  const auto summary =
      summarize_teardown(entry.semantic.core().records(), entry.semantic.pending().size());
  const bool records = summary.records != 0;
  const bool audit = summary.needs_audit();
  const bool pending = summary.queued != 0;
  const bool composition = entry.composition != nullptr;
  const bool cleanup = entry.cleanup.pending();
  blockers.records += records;
  blockers.audit += audit;
  blockers.pending += pending;
  blockers.composition += composition;
  blockers.cleanup += cleanup;
  // AsyncPumpSession and LayoutReprobeSession use find_entry_alive(entry, generation).
  // A late grant is a no-op after teardown, as it is on pop and deactivate. A blurred
  // Firefox field may never grant the session and leave its in-flight flag set indefinitely.
  return !records && !audit && !pending && !composition && !cleanup;
}

} // namespace

ContextEntry::ContextEntry(std::uint64_t context_id, ServiceBackend &backend,
                           ITfDocumentMgr *dim, ITfContext *pic)
    : document_mgr(dim), context(pic), semantic(context_id, kLedgerCapacity + 1, backend, 1) {
  if (document_mgr) {
    document_mgr->AddRef();
  }
  if (context) {
    context->AddRef();
    context->QueryInterface(IID_IUnknown, reinterpret_cast<void **>(identity.out()));
  }
}

ContextEntry::~ContextEntry() { release_tsf_refs(); }

void ContextEntry::release_tsf_refs() {
  release_layout_sink(); // unadvise before giving up the context reference
  if (auto *held = std::exchange(composition, nullptr))
    held->Release();
  if (auto *held = std::exchange(context, nullptr))
    held->Release();
  if (auto *held = std::exchange(document_mgr, nullptr))
    held->Release();
}

void ContextEntry::release_layout_sink() {
  // The layout relationship is over, so nothing in this entry waits for a layout change any
  // more — including a page deferred for want of an anchor. Cleared before the cookie test,
  // because the flag can be set on a context whose sink was never advised.
  layout_reprobe_pending = false;
  candidate_page_deferred = false;
  fresh.reset();
  const DWORD selection = selection_cookie;
  selection_cookie = TF_INVALID_COOKIE;
  if (layout_sink_cookie == 0 && selection == TF_INVALID_COOKIE)
    return;
  const DWORD cookie = layout_sink_cookie;
  layout_sink_cookie = 0;
  if (context == nullptr)
    return;
  ITfSource *source = nullptr;
  if (SUCCEEDED(context->QueryInterface(IID_ITfSource, reinterpret_cast<void **>(&source))) &&
      source != nullptr) {
    if (cookie)
      source->UnadviseSink(cookie);
    if (selection != TF_INVALID_COOKIE)
      source->UnadviseSink(selection);
    source->Release();
  }
}

std::shared_ptr<ContextEntry> ContextRegistry::hold_entry(ContextEntry *entry) {
  for (auto &item : entries_)
    if (item.get() == entry)
      return item;
  return {};
}

ContextEntry *ContextRegistry::find_entry(ITfContext *pic) {
  auto identity = qi<IUnknown>(pic, IID_IUnknown);
  if (!identity)
    return nullptr;
  for (auto &entry : entries_) {
    if (entry->identity.get() == identity.get()) {
      return entry.get();
    }
  }
  return nullptr;
}

ContextEntry *ContextRegistry::find_entry_alive(void *entry, std::uint64_t generation) {
  for (auto &candidate : entries_) {
    if (candidate.get() == entry && same_entry_generation(generation, candidate->generation)) {
      return candidate.get();
    }
  }
  return nullptr;
}

ContextEntry *ContextRegistry::resolve(ITfContext *pic, ITfThreadMgr *thread_mgr,
                                       ServiceBackend *backend, const Teardown &teardown) {
  if (ContextEntry *found = find_entry(pic)) {
    touch(*found);
    return found;
  }
  // Only cold resolution belongs to k_link. A warm lookup is local work.
  struct ColdSpan {
    KeySample *sample = KeySample::current;
    KeySample::Tick start = sample ? sample->clock() : 0;
    ~ColdSpan() {
      if (sample)
        sample->link += sample->clock() - start;
    }
  } span;
  if (!qi<IUnknown>(pic, IID_IUnknown) || !backend)
    return nullptr;

#ifdef FUSION_WITH_FCITX5
  // Bounded reconnect on the context path: a Host that became available after
  // the context was first needed is reachable without an IME switch. Failure is
  // fail-open (the key stays application-owned), never a semantic verdict.
  if (!backend->ensure_link(std::chrono::milliseconds(200))) {
    if (span.sample)
      span.sample->link_failed = true;
    return nullptr;
  }
#endif
  sweep_dead(teardown);
  ComRef<ITfDocumentMgr> document;
  ComRef<ITfContext> top;
  if (thread_mgr && SUCCEEDED(thread_mgr->GetFocus(document.out())) && document &&
      FAILED(document->GetTop(top.out())))
    top.reset();
  const bool incoming_focused = top.get() == pic;
  evict_lru(top.get(), incoming_focused, teardown);
  if (entries_.size() >= kContextHardLimit) {
    diag::diagf("ENTRY_CAPACITY", "entries=%zu", entries_.size());
    return nullptr;
  }

  ITfDocumentMgr *dim = incoming_focused ? document.get() : nullptr;
  auto entry =
      std::make_shared<ContextEntry>(next_context_id_++, *backend, dim, pic);
  entry->generation = next_generation_++;
  touch(*entry);
  ContextEntry *raw = entry.get();
  entries_.push_back(std::move(entry));
  diag::diagf("ENTRY_CREATE", "cid=%" PRIu64 " ctx=%p dim=%p entries=%zu", raw->semantic.context_id(),
        static_cast<void *>(pic), static_cast<void *>(dim), entries_.size());
#ifdef FUSION_WITH_FCITX5
  // Keep the entry for the next key. A failed cold bind already spent
  // this callback's request budget, so do not reconnect in prepare_entry.
  if (!raw->semantic.semantic_ready())
    return nullptr;
#endif
  return raw;
}

void ContextRegistry::touch(ContextEntry &entry) { entry.last_use_ = next_use_++; }

void ContextRegistry::touch_top(ITfDocumentMgr *document, ITfContext *popping) {
  ComRef<ITfContext> top;
  if (!document || FAILED(document->GetTop(top.out())) || !top)
    return;
  if (top.get() == popping &&
      (FAILED(document->GetBase(top.out())) || top.get() == popping))
    return;
  if (auto *entry = find_entry(top.get()))
    touch(*entry);
}

void ContextRegistry::sweep_dead(const Teardown &teardown) {
  // Keep the entry that lifecycle callbacks can remove during a COM call alive until
  // its membership has been checked again. Iterate over a bounded snapshot
  // because a COM call can synchronously notify the lifecycle sink.
  for (const auto &entry : std::vector(entries_)) {
    if (detached(*entry) && find_entry_alive(entry.get(), entry->generation))
      evict(*entry, "dead", teardown);
  }
}

void ContextRegistry::evict_lru(ITfContext *top, bool incoming_focused,
                                 const Teardown &teardown) {
  const auto *focused = find_entry(top);
  const std::size_t retained_limit =
      kRecentContextLimit + (focused ? 1 : 0) - (incoming_focused ? 0 : 1);
  while (entries_.size() > retained_limit) {
    ContextEntry *oldest = nullptr;
    EvictionBlockers blockers;
    for (auto &entry : entries_)
      if (entry.get() != focused && clean_for_eviction(*entry, blockers) &&
          (!oldest || entry->last_use_ < oldest->last_use_))
        oldest = entry.get();
    if (!oldest) {
      diag::diagf("ENTRY_EVICT_BLOCKED",
                  "reason=no-clean entries=%zu records=%zu audit=%zu pending=%zu composition=%zu "
                  "cleanup=%zu",
                  entries_.size(), blockers.records, blockers.audit, blockers.pending,
                  blockers.composition, blockers.cleanup);
      return;
    }
    evict(*oldest, "lru", teardown);
  }
}

void ContextRegistry::evict(ContextEntry &entry, const char *reason, const Teardown &teardown) {
  const auto cid = entry.semantic.context_id();
  // A reference release can notify TSF sinks. First remove the entry from the
  // vector so reentrant lookups see it as gone. Late edit sessions and queued
  // resets can still hold the fenced entry, so release its TSF references now.
  const auto held = hold_entry(&entry);
  erase(entry, reason, teardown);
  held->release_tsf_refs();
  held->cleanup_identity.reset();
  held->identity.reset();
  diag::diagf("ENTRY_EVICT", "cid=%" PRIu64 " reason=%s entries=%zu", cid, reason, size());
}

bool ContextRegistry::context_reports_document(ContextEntry &entry, ITfDocumentMgr *pdim) {
  // An entry created while its context was not the focused document's top context
  // has no recorded document manager; ask the live context instead so document
  // destruction cannot leave a semantically live Fusion context (and its Host
  // binding) behind. A failed or foreign lookup keeps the previous behaviour.
  if (pdim == nullptr || entry.context == nullptr)
    return false;
  ComRef<ITfDocumentMgr> document;
  if (FAILED(entry.context->GetDocumentMgr(document.out())) || !document)
    return false;
  return document.get() == pdim;
}

std::size_t ContextRegistry::count_recorded(ITfDocumentMgr *document) const {
  std::size_t count = 0;
  for (const auto &entry : entries_)
    if (document != nullptr && entry->document_mgr == document)
      ++count;
  return count;
}

void ContextRegistry::visit_document(ITfDocumentMgr *document,
                                     const std::function<void(ContextEntry &)> &visitor) {
  for (auto &entry : entries_)
    if (entry->document_mgr == document || context_reports_document(*entry, document))
      visitor(*entry);
}

void ContextRegistry::erase(ContextEntry &entry, const char *reason, const Teardown &teardown) {
  teardown(entry, reason);
  entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                [&](const auto &item) { return item.get() == &entry; }),
                 entries_.end());
}

ContextRegistry::DocumentTeardown
ContextRegistry::erase_document(ITfDocumentMgr *pdim, bool end_context, const Teardown &teardown) {
  DocumentTeardown result;
  for (auto it = entries_.begin(); it != entries_.end();) {
    ContextEntry &entry = **it;
    const bool recorded = entry.document_mgr != nullptr && entry.document_mgr == pdim;
    const bool reported = !recorded && context_reports_document(entry, pdim);
    if (end_context && (recorded || reported)) {
      if (result.reclaimed == 0)
        result.first_cid = entry.semantic.context_id();
      diag::diagf("ENTRY_DESTROY", "cid=%" PRIu64 " via=%s", entry.semantic.context_id(),
            reported ? "context-document" : "recorded-document");
      teardown(entry, reported ? "docmgr-reported" : "docmgr");
      it = entries_.erase(it);
      ++result.reclaimed;
    } else {
      ++it;
    }
  }
  return result;
}

void ContextRegistry::clear(const char *reason, const Teardown &teardown) {
  for (auto &entry : entries_) {
    teardown(*entry, reason);
  }
  entries_.clear();
}

} // namespace fusion::tsf
