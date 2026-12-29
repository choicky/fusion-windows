#pragma once
#include "tsf/service.hpp"
#include "tsf_com_fixture.hpp"

#include <algorithm>
#include <deque>
#include <exception>
#include <functional>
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
  bool unreadable = false;
  bool empty_read = false;
  bool report_end = false; // hide the suffix without changing the document
  unsigned selection_reads = 0;
  std::vector<std::wstring> undo;
  bool refuse_selection = false;
  unsigned refused_carets = 0;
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
    // Selection endpoints track a deletion in the document. Leaving them
    // at the old offsets makes the next edit address unrelated text.
    if (length == 0 && end > start) {
      auto adjust = [&](std::size_t &offset) {
        if (offset > start)
          offset -= std::min<std::size_t>(offset, end) - start;
      };
      adjust(store_.selection_start);
      adjust(store_.caret);
    }
    store_.undo.push_back(store_.text);
    store_.text.replace(start, end - start, text, static_cast<std::size_t>(length));
    end = start + static_cast<std::size_t>(length);
    ++store_.writes;
    return S_OK;
  }
  STDMETHODIMP GetText(TfEditCookie, DWORD, WCHAR *out, ULONG max, ULONG *actual) override {
    if (store_.empty_read) {
      *actual = 0;
      return S_OK;
    }
    if (store_.unreadable)
      return E_FAIL;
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
  STDMETHODIMP ShiftStart(TfEditCookie, LONG count, LONG *moved, const TF_HALTCOND *) override {
    if (count < 0) {
      *moved = (std::max)(count, -static_cast<LONG>(start));
      start -= static_cast<std::size_t>(-*moved);
      return S_OK;
    }
    *moved = (std::min)(count, static_cast<LONG>(end - start));
    start += *moved;
    return S_OK;
  }
  STDMETHODIMP ShiftEnd(TfEditCookie, LONG count, LONG *moved, const TF_HALTCOND *) override {
    *moved = store_.report_end ? 0 : (std::min)(count, static_cast<LONG>(store_.text.size() - end));
    end += *moved;
    return S_OK;
  }
  STDMETHODIMP ShiftStartToRange(TfEditCookie, ITfRange *, TfAnchor) override { return E_NOTIMPL; }
  STDMETHODIMP ShiftEndToRange(TfEditCookie, ITfRange *, TfAnchor) override { return E_NOTIMPL; }
  STDMETHODIMP ShiftStartRegion(TfEditCookie, TfShiftDir, BOOL *) override { return E_NOTIMPL; }
  STDMETHODIMP ShiftEndRegion(TfEditCookie, TfShiftDir, BOOL *) override { return E_NOTIMPL; }
  STDMETHODIMP IsEmpty(TfEditCookie, BOOL *value) override {
    *value = start == end;
    return S_OK;
  }
  STDMETHODIMP IsEqualStart(TfEditCookie, ITfRange *other, TfAnchor anchor, BOOL *value) override {
    auto *range = static_cast<Range *>(other);
    *value = start == (anchor == TF_ANCHOR_START ? range->start : range->end);
    return S_OK;
  }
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

// The context's active view for the candidate-presentation checks: one caller-supplied
// screen rectangle and application window, so the real anchor probe, owner resolution and
// placement path can run without a real TSF application.
class ContextView final : public TestCom<ITfContextView> {
public:
  RECT text_ext{100, 100, 160, 124};
  HWND window = nullptr;
  std::function<void()> feedback;
  bool text_ext_ok = true;
  STDMETHODIMP GetRangeFromPoint(TfEditCookie, const POINT *, DWORD, ITfRange **out) override {
    if (out != nullptr)
      *out = nullptr;
    return E_NOTIMPL;
  }
  STDMETHODIMP GetTextExt(TfEditCookie, ITfRange *, RECT *rect, BOOL *clipped) override {
    if (rect == nullptr || clipped == nullptr)
      return E_POINTER;
    *clipped = FALSE;
    if (!text_ext_ok)
      return E_FAIL;
    *rect = text_ext;
    if (feedback)
      feedback();
    return S_OK;
  }
  STDMETHODIMP GetScreenExt(RECT *rect) override {
    if (rect == nullptr)
      return E_POINTER;
    *rect = text_ext;
    return S_OK;
  }
  STDMETHODIMP GetWnd(HWND *out) override {
    if (out == nullptr)
      return E_POINTER;
    *out = window;
    return S_OK;
  }
};

class EditingContext final : public Context,
                             public ITfSource,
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
  ContextView view;
  bool active_view = false;
  bool allow_read_sessions = false;
  bool refuse_start = false;
  bool refuse_sync = false;
  bool refuse_async = false;
  bool keyboard_disabled = false;
  unsigned session_requests = 0;
  unsigned write_sync_requests = 0;
  unsigned write_async_requests = 0;
  unsigned read_async_requests = 0;
  unsigned insertions = 0;
  ITfTextLayoutSink *layout_sink = nullptr;
  ITfTextEditSink *edit_sink = nullptr;
  bool refuse_sink = false;
  void notify_selection() {
    struct Change final : TestCom<ITfEditRecord> {
      STDMETHODIMP GetSelectionStatus(BOOL *changed) override {
        *changed = TRUE;
        return S_OK;
      }
      STDMETHODIMP GetTextAndPropertyUpdates(DWORD, const GUID **, ULONG,
                                             IEnumTfRanges **) override {
        return E_NOTIMPL;
      }
    } record;
    if (edit_sink)
      edit_sink->OnEndEdit(this, 1, &record);
  }
  STDMETHODIMP AdviseSink(REFIID iid, IUnknown *sink, DWORD *cookie) override {
    if (iid == IID_ITfTextEditSink && !edit_sink && !refuse_sink) {
      *cookie = 2;
      return sink->QueryInterface(IID_PPV_ARGS(&edit_sink));
    }
    if (iid != IID_ITfTextLayoutSink || layout_sink)
      return E_NOINTERFACE;
    *cookie = 1;
    return sink->QueryInterface(IID_PPV_ARGS(&layout_sink));
  }
  STDMETHODIMP UnadviseSink(DWORD cookie) override {
    if (cookie == 2 && edit_sink) {
      edit_sink->Release();
      edit_sink = nullptr;
      return S_OK;
    }
    if (layout_sink)
      layout_sink->Release();
    layout_sink = nullptr;
    return S_OK;
  }
  void layout() {
    if (layout_sink)
      layout_sink->OnLayoutChange(this, TF_LC_CHANGE, &view);
  }

  STDMETHODIMP QueryInterface(REFIID iid, void **out) override {
    if (iid == IID_ITfSource)
      *out = static_cast<ITfSource *>(this);
    else if (iid == __uuidof(ITfContextComposition))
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
  STDMETHODIMP GetActiveView(ITfContextView **out) override {
    if (!active_view)
      return Context::GetActiveView(out);
    return get<ITfContextView>(&view, out);
  }
  STDMETHODIMP RequestEditSession(TfClientId, ITfEditSession *session, DWORD flags,
                                  HRESULT *result) override {
    ++session_requests;
    const bool write = (flags & TF_ES_READWRITE) == TF_ES_READWRITE;
    if (!write && !(allow_read_sessions && (flags & TF_ES_ASYNC) != 0 &&
                    (flags & TF_ES_READ) == TF_ES_READ)) {
      *result = E_FAIL;
      return S_OK;
    }
    if ((flags & TF_ES_ASYNC) != 0) {
      if (write)
        ++write_async_requests;
      else
        ++read_async_requests;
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
  STDMETHODIMP GetEnd(TfEditCookie, ITfRange **out) override {
    auto *range = new Range(store, true);
    range->start = range->end = store.report_end ? store.caret : store.text.size();
    *out = range;
    return S_OK;
  }
  STDMETHODIMP GetSelection(TfEditCookie, ULONG, ULONG, TF_SELECTION *out,
                           ULONG *fetched) override {
    ++store.selection_reads;
    selection.start = store.selection_start;
    selection.end = store.caret;
    *fetched = 1;
    out->style = {TF_AE_END, FALSE};
    return get<ITfRange>(&selection, &out->range);
  }
  STDMETHODIMP SetSelection(TfEditCookie, ULONG, const TF_SELECTION *value) override {
    if (store.refuse_selection) {
      ++store.refused_carets;
      return E_FAIL;
    }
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

// The TIP reads the calling thread's keyboard state on every callback. Neutralize
// it only for that call, even when the desktop user is typing during the test.
class NeutralKeyboard {
public:
  NeutralKeyboard() {
    BYTE neutral[256]{};
    require(GetKeyboardState(saved_) && SetKeyboardState(neutral), "isolate fixture keyboard");
  }
  ~NeutralKeyboard() {
    if (!SetKeyboardState(saved_))
      std::terminate();
  }
  NeutralKeyboard(const NeutralKeyboard &) = delete;
  NeutralKeyboard &operator=(const NeutralKeyboard &) = delete;

private:
  BYTE saved_[256]{};
};

struct EditFixture {
  Document document;
  EditingContext context{document};
  TextService service;
  ContextEntry *entry;

#ifdef FUSION_R69_FIXTURE
  explicit EditFixture(std::unique_ptr<Backend> backend) {
    service.fixture_backend(std::move(backend));
#else
  EditFixture() {
#endif
    NeutralKeyboard keyboard;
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
    NeutralKeyboard keyboard;
    BOOL eaten = FALSE;
    require(SUCCEEDED(service.OnKeyDown(&context, key, 0, &eaten)), "key dispatch");
    return eaten != FALSE;
  }
  bool claim(WPARAM key) {
    NeutralKeyboard keyboard;
    BOOL eaten = FALSE;
    require(SUCCEEDED(service.OnTestKeyDown(&context, key, 0, &eaten)), "test key");
    return eaten != FALSE;
  }
  Key queue(Kind kind, const char *text, std::uint64_t dependency = 0,
            std::optional<std::uint32_t> cursor = {}, std::string mark = {}, bool motion = false) {
    auto key = entry->semantic.core().own(kind, true);
    require(key.has_value(), "queue admitted key");
    if (kind == Kind::State) {
      entry->semantic.enqueue_state(*key, text);
    } else {
      require(entry->semantic.core().propose_effect(*key, dependency) == Result::Accepted,
              "queue proposed effect");
      entry->semantic.enqueue_effect(*key, text, cursor, std::move(mark), motion);
    }
    return *key;
  }
  enum class Callbacks { Test, Key, Both, RepeatedTest };
  static void stamp_message() {
    // Give the callbacks a real message time without sending input.
    MSG message{};
    constexpr UINT stamp = WM_APP + 71;
    require(PostThreadMessageW(GetCurrentThreadId(), stamp, 0, 0) &&
                PeekMessageW(&message, reinterpret_cast<HWND>(-1), stamp, stamp, PM_REMOVE),
            "private message timestamp");
  }
  void echo_arrow(WPARAM key, Callbacks shape, bool marked = false) {
    stamp_message();
    const auto previous = SetMessageExtraInfo(marked ? PairMotion::marker : 0);
    for (bool up : {false, true}) {
      const LPARAM flags = (1L << 24) | (up ? static_cast<LPARAM>(0xc0000000u) : 0);
      BOOL eaten = TRUE;
      auto test = up ? &TextService::OnTestKeyUp : &TextService::OnTestKeyDown;
      auto dispatch = up ? &TextService::OnKeyUp : &TextService::OnKeyDown;
      if (shape != Callbacks::Key)
        require((service.*test)(&context, key, flags, &eaten) == S_OK && !eaten, "echo T passes");
      if (shape == Callbacks::RepeatedTest)
        require((service.*test)(&context, key, flags, &eaten) == S_OK && !eaten, "echo T repeats");
      if (shape != Callbacks::Test)
        require((service.*dispatch)(&context, key, flags, &eaten) == S_OK && !eaten,
                "echo K passes");
    }
    SetMessageExtraInfo(previous);
  }
  void start_old_preedit() {
    queue(Kind::State, "old");
    require(service.apply_frontend(*entry, 1) == 1 && context.store.text == L"prefixold",
            "fixture has older composition");
  }
};

} // namespace
} // namespace fusion::test
