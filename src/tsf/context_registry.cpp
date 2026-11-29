#include "tsf/context_registry.hpp"

#include "tsf/diag.hpp"
#include "tsf/observation.hpp"

#include <algorithm>
#include <chrono>
#include <cinttypes>

namespace fusion::tsf {

namespace {

using detail::qi;
using diag::detail::diagf;

constexpr std::size_t kLedgerCapacity = 64; // development bound

} // namespace

ContextEntry::ContextEntry(std::uint64_t context_id, std::size_t capacity, ServiceBackend &backend,
                           ITfDocumentMgr *dim, ITfContext *pic)
    : document_mgr(dim), context(pic), semantic(context_id, capacity + 1, backend, 1) {
  if (document_mgr) {
    document_mgr->AddRef();
  }
  if (context) {
    context->AddRef();
    context->QueryInterface(IID_IUnknown, reinterpret_cast<void **>(identity.out()));
  }
}

void ContextEntry::release_layout_sink() {
  // The layout relationship is over, so nothing in this entry waits for a layout change any
  // more — including a page deferred for want of an anchor. Cleared before the cookie test,
  // because the flag can be set on a context whose sink was never advised.
  layout_reprobe_pending = false;
  candidate_page_deferred = false;
  if (layout_sink_cookie == 0)
    return;
  const DWORD cookie = layout_sink_cookie;
  layout_sink_cookie = 0;
  if (context == nullptr)
    return;
  ITfSource *source = nullptr;
  if (SUCCEEDED(context->QueryInterface(IID_ITfSource, reinterpret_cast<void **>(&source))) &&
      source != nullptr) {
    source->UnadviseSink(cookie);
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

ContextEntry *ContextRegistry::resolve(ITfContext *pic, ITfThreadMgr *thread_mgr, ServiceBackend *backend) {
  if (ContextEntry *found = find_entry(pic))
    return found;
  if (!qi<IUnknown>(pic, IID_IUnknown) || entries_.size() >= kLedgerCapacity)
    return nullptr;
  ITfDocumentMgr *dim = nullptr;
  if (thread_mgr) {
    if (SUCCEEDED(thread_mgr->GetFocus(&dim)) && dim != nullptr) {
      ITfContext *top = nullptr;
      const bool matches = SUCCEEDED(dim->GetTop(&top)) && top != nullptr && top == pic;
      if (top != nullptr) {
        top->Release();
      }
      if (!matches) {
        dim->Release();
        dim = nullptr;
      }
    } else {
      dim = nullptr;
    }
  }
#ifdef FUSION_WITH_FCITX5
  // Bounded reconnect on the context path: a Host that became available after
  // the context was first needed is reachable without an IME switch. Failure is
  // fail-open (the key stays application-owned), never a semantic verdict.
  if (!backend || !backend->ensure_link(std::chrono::milliseconds(200)))
    return nullptr;
#endif
  auto entry =
      std::make_shared<ContextEntry>(next_context_id_++, kLedgerCapacity, *backend, dim, pic);
  if (dim)
    dim->Release(); // ContextEntry retains its own reference; release GetFocus's.
  entry->generation = next_generation_++;
  ContextEntry *raw = entry.get();
  entries_.push_back(std::move(entry));
  diagf("ENTRY_CREATE", "cid=%" PRIu64 " ctx=%p dim=%p entries=%zu", raw->semantic.context_id(),
        static_cast<void *>(pic), static_cast<void *>(dim), entries_.size());
  return raw;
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

std::size_t ContextRegistry::erase_document(ITfDocumentMgr *pdim, bool end_context,
                                            const Teardown &teardown) {
  std::size_t reclaimed = 0;
  for (auto it = entries_.begin(); it != entries_.end();) {
    ContextEntry &entry = **it;
    const bool recorded = entry.document_mgr != nullptr && entry.document_mgr == pdim;
    const bool reported = !recorded && context_reports_document(entry, pdim);
    if (end_context && (recorded || reported)) {
      diagf("ENTRY_DESTROY", "cid=%" PRIu64 " via=%s", entry.semantic.context_id(),
            reported ? "context-document" : "recorded-document");
      teardown(entry, reported ? "docmgr-reported" : "docmgr");
      it = entries_.erase(it);
      ++reclaimed;
    } else {
      ++it;
    }
  }
  return reclaimed;
}

void ContextRegistry::clear(const char *reason, const Teardown &teardown) {
  for (auto &entry : entries_) {
    teardown(*entry, reason);
  }
  entries_.clear();
}

} // namespace fusion::tsf
