#include "tsf/service.hpp"
#include "tsf_com_fixture.hpp"

#include <algorithm>
#include <deque>
#include <string_view>

// The existing registry fixture supplies COM identity and context lifetime.
// These added interfaces supply the document mutation and grant controls that
// the portable orchestration fixture cannot exercise.
namespace fusion::test {
namespace {
using namespace tsf;
using namespace tsf_fixture;

struct Store {
  std::wstring text = L"prefix";
  std::size_t caret = text.size();
  std::size_t selection_start = caret;
  bool refuse_write = false;
  bool refuse_all_writes = false;
  bool mismatch = false;
  unsigned writes = 0;
};

class Range final : public TestCom<ITfRange> {
public:
  explicit Range(Store &store, bool heap = false) : store_(store), heap_(heap) {}
  std::size_t start = 0;
  std::size_t end = 0;

  STDMETHODIMP_(ULONG) Release() override {
    const ULONG remaining = TestCom::Release();
    if (remaining == 0 && heap_)
      delete this;
    return remaining;
  }
  STDMETHODIMP SetText(TfEditCookie, DWORD, const WCHAR *text, LONG length) override {
    if (std::exchange(store_.refuse_write, false) || store_.refuse_all_writes)
      return E_FAIL;
    store_.text.replace(start, end - start, text, static_cast<std::size_t>(length));
    end = start + static_cast<std::size_t>(length);
    ++store_.writes;
    return S_OK;
  }
  STDMETHODIMP GetText(TfEditCookie, DWORD, WCHAR *out, ULONG max, ULONG *actual) override {
    *actual = static_cast<ULONG>(std::min<std::size_t>(max, end - start));
    std::copy_n(store_.text.data() + start, *actual, out);
    if (std::exchange(store_.mismatch, false) && *actual != 0)
      out[0] = L'?';
    return S_OK;
  }
  STDMETHODIMP Collapse(TfEditCookie, TfAnchor anchor) override {
    start = end = anchor == TF_ANCHOR_END ? end : start;
    return S_OK;
  }
  STDMETHODIMP Clone(ITfRange **out) override {
    auto *copy = new Range(store_, true);
    copy->start = start;
    copy->end = end;
    *out = copy;
    return S_OK;
  }
  STDMETHODIMP GetFormattedText(TfEditCookie, IDataObject **) override { return E_NOTIMPL; }
  STDMETHODIMP GetEmbedded(TfEditCookie, REFGUID, REFIID, IUnknown **) override { return E_NOTIMPL; }
  STDMETHODIMP InsertEmbedded(TfEditCookie, DWORD, IDataObject *) override { return E_NOTIMPL; }
  STDMETHODIMP ShiftStart(TfEditCookie, LONG, LONG *, const TF_HALTCOND *) override { return E_NOTIMPL; }
  STDMETHODIMP ShiftEnd(TfEditCookie, LONG, LONG *, const TF_HALTCOND *) override { return E_NOTIMPL; }
  STDMETHODIMP ShiftStartToRange(TfEditCookie, ITfRange *, TfAnchor) override { return E_NOTIMPL; }
  STDMETHODIMP ShiftEndToRange(TfEditCookie, ITfRange *, TfAnchor) override { return E_NOTIMPL; }
  STDMETHODIMP ShiftStartRegion(TfEditCookie, TfShiftDir, BOOL *) override { return E_NOTIMPL; }
  STDMETHODIMP ShiftEndRegion(TfEditCookie, TfShiftDir, BOOL *) override { return E_NOTIMPL; }
  STDMETHODIMP IsEmpty(TfEditCookie, BOOL *) override { return E_NOTIMPL; }
  STDMETHODIMP IsEqualStart(TfEditCookie, ITfRange *, TfAnchor, BOOL *) override { return E_NOTIMPL; }
  STDMETHODIMP IsEqualEnd(TfEditCookie, ITfRange *, TfAnchor, BOOL *) override { return E_NOTIMPL; }
  STDMETHODIMP CompareStart(TfEditCookie, ITfRange *, TfAnchor, LONG *) override { return E_NOTIMPL; }
  STDMETHODIMP CompareEnd(TfEditCookie, ITfRange *, TfAnchor, LONG *) override { return E_NOTIMPL; }
  STDMETHODIMP AdjustForInsert(TfEditCookie, ULONG, BOOL *) override { return E_NOTIMPL; }
  STDMETHODIMP GetGravity(TfGravity *, TfGravity *) override { return E_NOTIMPL; }
  STDMETHODIMP SetGravity(TfEditCookie, TfGravity, TfGravity) override { return E_NOTIMPL; }
  STDMETHODIMP GetContext(ITfContext **) override { return E_NOTIMPL; }

private:
  Store &store_;
  bool heap_;
};

class LiveComposition final : public TestCom<ITfComposition> {
public:
  explicit LiveComposition(Range &range) : range_(range) {}
  bool refuse_end = false;
  bool refuse_range = false;
  ITfCompositionSink *sink = nullptr;
  unsigned ended = 0;
  STDMETHODIMP GetRange(ITfRange **out) override {
    if (std::exchange(refuse_range, false))
      return E_FAIL;
    return get<ITfRange>(&range_, out);
  }
  STDMETHODIMP EndComposition(TfEditCookie ec) override {
    if (std::exchange(refuse_end, false))
      return E_FAIL;
    ++ended;
    if (sink)
      sink->OnCompositionTerminated(ec, this);
    return S_OK;
  }
  STDMETHODIMP ShiftStart(TfEditCookie, ITfRange *) override { return E_NOTIMPL; }
  STDMETHODIMP ShiftEnd(TfEditCookie, ITfRange *) override { return E_NOTIMPL; }

private:
  Range &range_;
};

class KeyboardDisabled final : public TestCom<ITfCompartment> {
public:
  STDMETHODIMP SetValue(TfClientId, const VARIANT *) override { return E_NOTIMPL; }
  STDMETHODIMP GetValue(VARIANT *out) override {
    VariantInit(out);
    out->vt = VT_I4;
    out->lVal = 1;
    return S_OK;
  }
};

class EditingContext final : public Context,
                             public ITfContextComposition,
                             public ITfInsertAtSelection,
                             public ITfCompartmentMgr {
public:
  explicit EditingContext(Document &document) : Context(document) {}

  Store store;
  Range selection{store};
  Range composed{store};
  Range inserted{store};
  LiveComposition composition{composed};
  bool refuse_start = false;
  bool refuse_sync = false;
  bool refuse_async = false;
  bool keyboard_disabled = false;
  unsigned write_sync_requests = 0;
  unsigned write_async_requests = 0;
  unsigned insertions = 0;

  STDMETHODIMP QueryInterface(REFIID iid, void **out) override {
    if (iid == __uuidof(ITfContextComposition))
      *out = static_cast<ITfContextComposition *>(this);
    else if (iid == __uuidof(ITfInsertAtSelection))
      *out = static_cast<ITfInsertAtSelection *>(this);
    else if (iid == __uuidof(ITfCompartmentMgr))
      *out = static_cast<ITfCompartmentMgr *>(this);
    else
      return Context::QueryInterface(iid, out);
    AddRef();
    return S_OK;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return Context::AddRef(); }
  STDMETHODIMP_(ULONG) Release() override { return Context::Release(); }
  STDMETHODIMP GetCompartment(REFGUID key, ITfCompartment **out) override {
    if (keyboard_disabled && key == GUID_COMPARTMENT_KEYBOARD_DISABLED)
      return get<ITfCompartment>(&disabled_, out);
    *out = nullptr;
    return E_FAIL;
  }
  STDMETHODIMP ClearCompartment(TfClientId, REFGUID) override { return E_NOTIMPL; }
  STDMETHODIMP EnumCompartments(IEnumGUID **) override { return E_NOTIMPL; }
  STDMETHODIMP RequestEditSession(TfClientId, ITfEditSession *session, DWORD flags,
                                  HRESULT *result) override {
    if ((flags & TF_ES_READWRITE) != TF_ES_READWRITE) {
      *result = E_FAIL;
      return S_OK;
    }
    if ((flags & TF_ES_ASYNC) != 0) {
      ++write_async_requests;
      *result = refuse_async ? E_FAIL : TF_S_ASYNC;
      if (!refuse_async) {
        session->AddRef();
        admitted_.emplace_back(session);
      }
    } else {
      ++write_sync_requests;
      *result = refuse_sync ? E_FAIL : session->DoEditSession(1);
    }
    return S_OK;
  }
  bool grant_one() {
    if (admitted_.empty())
      return false;
    ComRef<ITfEditSession> session(std::move(admitted_.front()));
    admitted_.pop_front();
    session->DoEditSession(1);
    return true;
  }
  void release_sessions() { admitted_.clear(); }
  STDMETHODIMP GetSelection(TfEditCookie, ULONG, ULONG, TF_SELECTION *out,
                           ULONG *fetched) override {
    selection.start = store.selection_start;
    selection.end = store.caret;
    *fetched = 1;
    out->style = {TF_AE_END, FALSE};
    return get<ITfRange>(&selection, &out->range);
  }
  STDMETHODIMP SetSelection(TfEditCookie, ULONG, const TF_SELECTION *value) override {
    store.selection_start = static_cast<Range *>(value->range)->start;
    store.caret = static_cast<Range *>(value->range)->end;
    return S_OK;
  }
  STDMETHODIMP StartComposition(TfEditCookie, ITfRange *range, ITfCompositionSink *sink,
                                ITfComposition **out) override {
    if (refuse_start)
      return E_FAIL;
    composed.start = static_cast<Range *>(range)->start;
    composed.end = static_cast<Range *>(range)->end;
    composition.sink = sink;
    return get<ITfComposition>(&composition, out);
  }
  STDMETHODIMP EnumCompositions(IEnumITfCompositionView **) override { return E_NOTIMPL; }
  STDMETHODIMP FindComposition(TfEditCookie, ITfRange *, IEnumITfCompositionView **) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP TakeOwnership(TfEditCookie, ITfCompositionView *, ITfCompositionSink *,
                            ITfComposition **) override { return E_NOTIMPL; }
  STDMETHODIMP InsertTextAtSelection(TfEditCookie ec, DWORD, const WCHAR *text, LONG length,
                                    ITfRange **out) override {
    ++insertions;
    inserted.start = store.selection_start;
    inserted.end = store.caret;
    const HRESULT hr = inserted.SetText(ec, 0, text, length);
    return SUCCEEDED(hr) ? get<ITfRange>(&inserted, out) : hr;
  }
  STDMETHODIMP InsertEmbeddedAtSelection(TfEditCookie, DWORD, IDataObject *, ITfRange **) override {
    return E_NOTIMPL;
  }

private:
  KeyboardDisabled disabled_;
  std::deque<ComRef<ITfEditSession>> admitted_;
};

struct EditFixture {
  Document document;
  EditingContext context{document};
  TextService service;
  ContextEntry *entry;

  EditFixture() {
    BOOL eaten = FALSE;
    require(SUCCEEDED(service.OnTestKeyDown(&context, 'A', 0, &eaten)), "context test key");
    entry = service.find_entry(&context);
    require(entry != nullptr, "fixture entry resolved");
    context.write_sync_requests = 0; // exclude the input-scope probe during setup
  }
  ~EditFixture() {
    service.Deactivate();
    context.release_sessions();
  }
  bool press(WPARAM key) {
    BOOL eaten = FALSE;
    require(SUCCEEDED(service.OnKeyDown(&context, key, 0, &eaten)), "key dispatch");
    return eaten != FALSE;
  }
  bool claim(WPARAM key) {
    BOOL eaten = FALSE;
    require(SUCCEEDED(service.OnTestKeyDown(&context, key, 0, &eaten)), "test key");
    return eaten != FALSE;
  }
  Key queue(Kind kind, const char *text, std::uint64_t dependency = 0) {
    auto key = entry->semantic.core().own(kind, true);
    require(key.has_value(), "queue admitted key");
    if (kind == Kind::State) {
      entry->semantic.enqueue_state(*key, text);
    } else {
      require(entry->semantic.core().propose_effect(*key, dependency) == Result::Accepted,
              "queue proposed effect");
      entry->semantic.enqueue_effect(*key, text);
    }
    return *key;
  }
  void start_old_preedit() {
    queue(Kind::State, "old");
    require(service.apply_frontend(*entry, 1) == 1 && context.store.text == L"prefixold",
            "fixture has older composition");
  }
};

void commit_after_refused_state(bool has_old_composition) {
  EditFixture f;
  if (has_old_composition) {
    f.start_old_preedit();
    f.context.store.refuse_write = true;
  } else {
    f.context.refuse_start = true;
  }
  const auto state = f.queue(Kind::State, "never");
  f.queue(Kind::Effect, "final", state.sequence);
  require(f.service.apply_frontend(*f.entry, 1) == 1 &&
              f.context.store.text == L"prefixfinal" && f.entry->semantic.pending().empty(),
          "dependent commit applies after the failed preedit");
  require(f.context.insertions == (has_old_composition ? 0u : 1u) &&
              f.context.composition.ended == (has_old_composition ? 1u : 0u),
          "commit uses the actual composition or selection");
  require(f.entry->recovery.counts().lost == 1, "one refused preedit counted");
}

void commit_cleanup() {
  for (bool fail_end : {false, true}) {
    EditFixture f;
    f.start_old_preedit();
    f.context.store.mismatch = true;
    f.context.composition.refuse_end = fail_end;
    const auto committed = f.queue(Kind::Effect, "final");
    f.queue(Kind::State, "next");
    const auto applied = f.service.apply_frontend(*f.entry, 1);
    if (fail_end) {
      require(applied == 1 && f.entry->cleanup.pending() && f.context.store.text == L"prefixfinal",
              "pending end cleanup leaves a successful commit applied");
      require(f.entry->semantic.core().records().at(1).key == committed &&
                  f.entry->semantic.core().records().at(1).terminal == Terminal::Applied,
              "failed end cannot make a successful write uncertain");
      require(f.context.grant_one() && !f.entry->cleanup.pending(), "cleanup actually ended");
      require(f.context.grant_one(), "cleanup resumed the existing pump");
    } else {
      require(applied == 2, "mismatched readback still allows the next preedit");
    }
    require(f.context.store.text == L"prefixfinalnext" && f.context.composition.ended == 1,
            "new preedit leaves committed text intact");
  }
}

void refused_selection(bool fail_get_range) {
  for (const bool fail_end : {false, true}) {
    EditFixture f;
    auto &c = f.context;
    c.store.selection_start = 2;
    c.composition.refuse_range = fail_get_range;
    c.store.refuse_write = !fail_get_range;
    c.composition.refuse_end = fail_end;
    const auto state = f.queue(Kind::State, "never");
    require(f.service.apply_frontend(*f.entry, 1) == 0 && c.store.text == L"prefix" &&
                c.store.writes == 0 && f.entry->recovery.counts().lost == 1,
            "a failed first write leaves the selection untouched and settles the STATE");
    require((f.entry->composition != nullptr) == fail_end &&
                f.entry->cleanup.pending() == fail_end &&
                (!fail_end || f.entry->cleanup_preserves_text),
            "detach immediately or retain a text-preserving cleanup");
    // An empty preedit is the document operation from Escape. F2 exercises
    // the same rejection cleanup used for forwarded keys with a live range.
    f.queue(Kind::State, "");
    (void)f.press(VK_F2);
    if (fail_end)
      require(c.grant_one(), "grant the retained cleanup");
    require(c.grant_one() && !c.grant_one() && f.entry->semantic.pending().empty() &&
                !f.entry->composition &&
                c.store.text == L"prefix" && c.store.writes == 0,
            "empty preedit and rejection cleanup preserve selected text");
    f.queue(Kind::Effect, "final", state.sequence);
    require(f.service.apply_frontend(*f.entry, 1) == 1 && c.store.text == L"prfinal" &&
                c.insertions == 1 && c.store.writes == 1 && c.composition.ended == 1 &&
                f.entry->semantic.pending().empty(),
            "later commit replaces the selection exactly once");
  }
}

void external_termination(bool preserves_text) {
  EditFixture f;
  auto &c = f.context;
  f.start_old_preedit();
  if (preserves_text) {
    c.composition.refuse_end = true;
    f.queue(Kind::Effect, "final");
    require(f.service.apply_frontend(*f.entry, 1) == 1, "commit before failed end applied");
  } else {
    c.refuse_sync = true;
    (void)f.press(VK_F2); // Forward requests cleanup, even if pending cleanup blocks native PASS.
  }
  require(f.entry->cleanup.pending() && f.entry->cleanup_preserves_text == preserves_text,
          "expected cleanup intent is pending");
  const auto first = f.queue(Kind::Effect, "one");
  if (preserves_text)
    f.queue(Kind::Effect, "two");
  require(SUCCEEDED(f.service.OnCompositionTerminated(1, &c.composition)) &&
              !f.entry->composition && !f.entry->cleanup.pending(),
          "external callback detaches the range and reconciles cleanup");
  if (preserves_text) {
    require(f.entry->semantic.pending().size() == 2 && c.store.text == L"prefixfinal" &&
                c.grant_one() && c.grant_one() && !c.grant_one() &&
                c.store.text == L"prefixfinalonetwo" && c.insertions == 2 &&
                f.entry->recovery.counts().lost == 0,
            "external preserving cleanup resumes FIFO after keeping committed text");
  } else {
    const auto &records = f.entry->semantic.core().records();
    require(std::any_of(records.begin(), records.end(), [&](const Record &record) {
              return record.key == first && record.terminal == Terminal::Cancelled;
            }) && f.entry->semantic.pending().empty() &&
                f.entry->recovery.counts().lost == 1 && c.grant_one() && !c.grant_one() &&
                c.store.text == L"prefixold" && c.store.writes == 1 && c.insertions == 0,
            "external clearing cleanup cancels the commit without a selection write");
  }
}

void async_order() {
  EditFixture f;
  f.context.refuse_sync = true;
  f.queue(Kind::Effect, "first");
  f.service.schedule_async_pump(*f.entry);
  require(f.press(VK_SPACE), "forwarded space queues behind the admitted work");
  require(f.press('B'), "character routes once behind admitted work");
  require(f.press(VK_F2), "non-character is eaten while the one drain is refused");
  require(f.entry->semantic.pending().size() == 3 && f.context.store.text == L"prefix" &&
              f.context.write_sync_requests == 1 && f.context.write_async_requests == 1,
          "one async session and one sync drain cover the waiting burst");
  require(f.context.grant_one() && !f.context.grant_one(), "one pump drained all queued work");
  require(f.context.store.text == L"prefixfirst b" && f.context.store.writes == 3,
          "original commit, forwarded space and preedit each wrote once in order");
  f.context.refuse_sync = false;
  require(!f.press(VK_F2), "non-character passes once clear");
  require(f.context.store.text == L"prefixfirst " && f.context.composition.ended == 1,
          "pass clears the live preedit and preserves committed text");

  EditFixture state_only;
  state_only.context.refuse_sync = true;
  state_only.queue(Kind::State, "pending");
  state_only.service.schedule_async_pump(*state_only.entry);
  require(!state_only.claim(VK_F5) && !state_only.press(VK_F5) &&
              state_only.context.write_sync_requests == 0,
          "T and K allow F5 with state-only waiting work");

  EditFixture policy;
  policy.context.refuse_sync = true;
  policy.context.keyboard_disabled = true;
  const auto earlier = policy.queue(Kind::Effect, "earlier");
  policy.service.schedule_async_pump(*policy.entry);
  require(policy.claim(VK_F5) && policy.press('A'), "the same effect barrier applies at T and K");
  require(policy.entry->semantic.core().records().size() == 1 &&
              policy.entry->semantic.pending().size() == 1 &&
              policy.entry->semantic.pending().front().key == earlier &&
              policy.context.write_sync_requests == 1 && policy.context.store.writes == 0,
          "a policy-denied character creates no record and performs no write");
  require(policy.context.grant_one() && policy.context.store.text == L"prefixearlier" &&
              !policy.press('A'), "denied character passes once earlier work clears");

  EditFixture refused;
  refused.context.store.refuse_all_writes = true;
  for (int i = 0; i < 4; ++i)
    require(refused.press('A'), "write-refused character dispatched");
  require(refused.context.write_sync_requests == 4 && refused.context.write_async_requests == 0 &&
              refused.entry->recovery.counts().lost == 4 &&
              refused.entry->semantic.pending().empty(),
          "each permanent refusal is attempted once and counted");

  EditFixture denied;
  denied.context.refuse_sync = denied.context.refuse_async = true;
  require(denied.press('A') && denied.entry->recovery.counts().lost == 1 &&
              denied.entry->semantic.pending().empty(),
          "both denied requests retire their work");

  EditFixture departing;
  departing.context.refuse_sync = true;
  require(departing.press('A') && departing.entry->semantic.pending().size() == 1,
          "teardown fixture has admitted waiting work");
  auto held_entry = departing.service.hold_entry(departing.entry);
  departing.service.Deactivate();
  require(held_entry->recovery.counts().lost == 1 && held_entry->semantic.pending().empty() &&
              departing.context.grant_one() && departing.context.store.writes == 0,
          "teardown accounts for queued work and fences the late grant");
}
} // namespace

bool run_tsf_edit_case(std::string_view name) {
  if (name == "commit_after_refused_preedit")
    commit_after_refused_state(true);
  else if (name == "commit_after_refused_start")
    commit_after_refused_state(false);
  else if (name == "commit_cleanup")
    commit_cleanup();
  else if (name == "refused_selection_settext")
    refused_selection(false);
  else if (name == "refused_selection_getrange")
    refused_selection(true);
  else if (name == "termination_preserving_cleanup")
    external_termination(true);
  else if (name == "termination_clearing_cleanup")
    external_termination(false);
  else if (name == "async_order")
    async_order();
  else
    return false;
  return true;
}
} // namespace fusion::test
