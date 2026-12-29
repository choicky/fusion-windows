#pragma once

#include "tsf/pair_edit.hpp"

#include "mock_backend.hpp"
#include "tsf/candidate_view.hpp"
#include "tsf/com_ptr.hpp"
#include "tsf/key_recovery.hpp"
#include "tsf/orchestration.hpp"
#include "tsf/semantic.hpp"

#include <msctf.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace fusion::tsf {

#ifdef FUSION_WITH_FCITX5
using ServiceBackend = fusion::Backend;
#else
using ServiceBackend = fusion::test::MockBackend;
#endif

enum class InputScopeClass { Unknown, Ordinary, Sensitive };

struct ContextEntry {
  ~ContextEntry();
  ITfDocumentMgr *document_mgr = nullptr; // ref-held; null for detached contexts
  ComRef<IUnknown> identity;
  ITfContext *context = nullptr; // ref-held identity key
  std::uint64_t generation = 1;  // bumped when the entry is destroyed
  ITfComposition *composition = nullptr;
  SemanticController semantic;
  KeyRecovery recovery; // R55: per-context recovery decisions, no COM dependency
  CleanupIntent cleanup;
  ComRef<IUnknown> cleanup_identity;
  bool cleanup_preserves_text = false;
  SelfEnd self_end;
  bool entry_needed = true;
  bool keyboard_closed = false;
  bool async_in_flight = false;
  // The current selection's TSF InputScope classification. Sensitive scopes
  // are never sent to Fcitx; unknown metadata preserves ordinary-field
  // behavior but is recorded as unknown.
  InputScopeClass input_scope = InputScopeClass::Unknown;
  // Last link identity observed for this context, purely for diagnostics: a
  // change means a disconnect, reconnect or incarnation/connection move.
  LinkStatus observed_link{};
  bool link_observed = false;

  ContextEntry(std::uint64_t context_id, ServiceBackend &backend,
               ITfDocumentMgr *dim, ITfContext *pic);

  // R46: drop this context's ITfTextLayoutSink registration. TSF holds the sink's only
  // reference, so unadvising is also what releases it; a cookie of 0 means there is nothing
  // to unadvise and the call does nothing.
  void release_layout_sink();

  // Stage 5 candidate presentation. Real frontend only: the view is created
  // lazily when a non-empty page must be shown and hidden on an empty page or a
  // fenced projection. candidate_anchor remembers the last caret position the
  // read-only probe resolved, so paging keeps the popup glued to the text.
  std::unique_ptr<CandidateView> candidates;
  POINT candidate_anchor{};
  bool candidate_anchor_valid = false;
  // R46: the anchor of the last probe that resolved one in this context. A text store that
  // answers TS_E_NOLAYOUT for the range it was asked about has not laid the text out yet;
  // the page then stays where this context's text last had a place instead of disappearing
  // for the rest of the word. Kept across compositions on purpose: R46 also fires on the
  // first key, when this context has no composition range to ask.
  POINT candidate_anchor_last{};
  bool candidate_anchor_last_valid = false;
  // R49: the application window the candidate popup is owned by, decided per entry — the
  // context's view window (ITfContextView::GetWnd) or, when no view reports one, the thread
  // focus. `candidate_owner_from_view` records which, for the one diagnostic line per show.
  HWND candidate_owner = nullptr;
  bool candidate_owner_from_view = false;
  // R46: the layout-change sink advised on this context, so a layout that arrives after a
  // TS_E_NOLAYOUT probe re-places the page that is already on screen. Cookie only.
  DWORD layout_sink_cookie = 0;
  DWORD selection_cookie = TF_INVALID_COOKIE;
  std::shared_ptr<pair_edit::Fresh> fresh;
  bool own_selection = false;
  std::uint64_t backspace_losses = 0;
  // R46: one re-probe is enough for one layout. Set when a notification asks for the async
  // session, cleared when that session runs, so a burst of notifications cannot stack a
  // session per notification behind the same popup.
  bool layout_reprobe_pending = false;
  // R46: a page exists but had no anchor to be placed at, so it is off screen waiting for a
  // layout change to supply one. Without the flag that page could never be re-placed: the
  // notification path only looked at a *visible* popup, and this one has nothing on screen.
  // Cleared by any show, any hide (every product-path hide goes through
  // `TextService::hide_candidate_page`), an empty page, and the teardown of the layout
  // relationship — so a page hidden because focus moved is never waiting for a layout.
  bool candidate_page_deferred = false;

private:
  friend class ContextRegistry;
  void release_tsf_refs();
  std::uint64_t last_use_ = 0;
};

// Owns the entries of one TIP activation. Calls run on that TIP's TSF thread.
class ContextRegistry {
public:
  // Returns the number of live entries, including any without a Host binding.
  std::size_t size() const { return entries_.size(); }

  // Reconciles through the supplied callback before erasing. Callbacks must
  // complete without throwing or changing registry membership.
  using Teardown = std::function<void(ContextEntry &, const char *)>;

  // Resolves a key's TSF context, creating an entry with the supplied thread manager
  // (optional) and backend (required for new entries). Refreshes recency. Before
  // creating, runs dead and LRU eviction through the supplied teardown callback.
  // Returns a borrowed entry, or null on invalid identity, hard capacity, or link failure.
  ContextEntry *resolve(ITfContext *pic, ITfThreadMgr *thread_mgr, ServiceBackend *backend,
                        const Teardown &teardown);

  // Refreshes recency for the supplied focused document's top context, if live.
  // During Pop, supplies the context being removed so the exposed context is
  // used even if TSF still reports the departing one as top. No result. A null
  // document, failed query or top without a live entry has no effect.
  void touch_top(ITfDocumentMgr *document, ITfContext *popping = nullptr);

  // Looks up the supplied COM identity, or the supplied address and generation.
  // Both return a borrowed entry, or null for an unknown or stale identity.
  ContextEntry *find_entry(ITfContext *pic);
  ContextEntry *find_entry_alive(void *entry, std::uint64_t generation);

  // Extends the lifetime of the supplied live entry, or returns an empty pointer.
  std::shared_ptr<ContextEntry> hold_entry(ContextEntry *entry);

  // Counts entries that recorded this document at creation. Null matches none.
  std::size_t count_recorded(ITfDocumentMgr *document) const;

  // Visits live entries in creation order. The visitor returns true to stop.
  // The document form skips entries neither recorded nor reported for that
  // document. A failed document query is treated as a nonmatch. Neither form
  // returns a result. The visitor must not mutate registry membership.
  template <typename Visitor> void visit(Visitor visitor) {
    for (auto &entry : entries_)
      if (visitor(*entry))
        break;
  }
  void visit_document(ITfDocumentMgr *document, const std::function<void(ContextEntry &)> &visitor);

  // Reconciles through the supplied callback before erasing. The single-entry
  // form takes a live entry and a diagnostic reason. The document form returns
  // the count and first context ID reclaimed. Both are zero when none are erased.
  // The all-entry form reconciles all entries before clearing them.
  void erase(ContextEntry &entry, const char *reason, const Teardown &teardown);
  struct DocumentTeardown {
    std::size_t reclaimed = 0;
    std::uint64_t first_cid = 0;
  };
  DocumentTeardown erase_document(ITfDocumentMgr *document, bool end_context,
                                  const Teardown &teardown);
  void clear(const char *reason, const Teardown &teardown);

private:
  static bool context_reports_document(ContextEntry &entry, ITfDocumentMgr *document);
  void touch(ContextEntry &entry);
  void sweep_dead(const Teardown &teardown);
  void evict_lru(ITfContext *top, bool incoming_focused, const Teardown &teardown);
  void evict(ContextEntry &entry, const char *reason, const Teardown &teardown);

  std::vector<std::shared_ptr<ContextEntry>> entries_;
  std::uint64_t next_context_id_ = 1;
  std::uint64_t next_generation_ = 1;
  std::uint64_t next_use_ = 1;
};

} // namespace fusion::tsf
