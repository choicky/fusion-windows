#include "tsf/context_registry.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <stdexcept>
#include <string_view>
#include <utility>

// This fixture exercises the real registry and semantic controller without a
// registered TIP, Fcitx instance, TSF edit lock or application window.
namespace fusion::tsf {
CandidateView::~CandidateView() {
  if (hwnd_ != nullptr)
    std::abort(); // no popup may be created by this test
}
} // namespace fusion::tsf

namespace {
using namespace fusion;
using namespace fusion::tsf;

void require(bool value, const char *message) {
  if (!value)
    throw std::runtime_error(message);
}

// Fixture-owned COM objects. The fixture outlives references held by the registry.
template <typename Interface> class TestCom : public Interface {
public:
  STDMETHODIMP QueryInterface(REFIID iid, void **out) override {
    *out = nullptr;
    if (iid != IID_IUnknown && iid != __uuidof(Interface))
      return E_NOINTERFACE;
    *out = static_cast<Interface *>(this);
    AddRef();
    return S_OK;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++references; }
  STDMETHODIMP_(ULONG) Release() override { return --references; }

  ULONG references = 1;
};

template <typename Interface> HRESULT get(Interface *value, Interface **out) {
  *out = value;
  if (!value)
    return S_FALSE;
  value->AddRef();
  return S_OK;
}

class ContextEnumeration final : public TestCom<IEnumTfContexts> {
public:
  ITfContext *next = nullptr;
  STDMETHODIMP Next(ULONG count, ITfContext **out, ULONG *fetched) override {
    require(count == 1, "fixture enumerates one stack member at a time");
    *fetched = next ? 1 : 0;
    return get(std::exchange(next, nullptr), out);
  }
  STDMETHODIMP Clone(IEnumTfContexts **) override { return E_NOTIMPL; }
  STDMETHODIMP Reset() override { return E_NOTIMPL; }
  STDMETHODIMP Skip(ULONG) override { return E_NOTIMPL; }
};

class Document final : public TestCom<ITfDocumentMgr> {
public:
  ITfContext *member = nullptr;
  STDMETHODIMP GetTop(ITfContext **out) override { return get(member, out); }
  STDMETHODIMP GetBase(ITfContext **out) override { return get(member, out); }
  STDMETHODIMP EnumContexts(IEnumTfContexts **out) override {
    enumeration_.next = member;
    return get<IEnumTfContexts>(&enumeration_, out);
  }
  STDMETHODIMP CreateContext(TfClientId, DWORD, IUnknown *, ITfContext **,
                             TfEditCookie *) override { return E_NOTIMPL; }
  STDMETHODIMP Push(ITfContext *) override { return E_NOTIMPL; }
  STDMETHODIMP Pop(DWORD) override { return E_NOTIMPL; }

private:
  ContextEnumeration enumeration_;
};

class Context final : public TestCom<ITfContext> {
public:
  explicit Context(Document &document) : document_(&document) { document.member = this; }
  STDMETHODIMP GetDocumentMgr(ITfDocumentMgr **out) override {
    return get<ITfDocumentMgr>(document_, out);
  }
  STDMETHODIMP RequestEditSession(TfClientId, ITfEditSession *, DWORD, HRESULT *) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP InWriteSession(TfClientId, BOOL *) override { return E_NOTIMPL; }
  STDMETHODIMP GetSelection(TfEditCookie, ULONG, ULONG, TF_SELECTION *, ULONG *) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP SetSelection(TfEditCookie, ULONG, const TF_SELECTION *) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP GetStart(TfEditCookie, ITfRange **) override { return E_NOTIMPL; }
  STDMETHODIMP GetEnd(TfEditCookie, ITfRange **) override { return E_NOTIMPL; }
  STDMETHODIMP GetActiveView(ITfContextView **) override { return E_NOTIMPL; }
  STDMETHODIMP EnumViews(IEnumTfContextViews **) override { return E_NOTIMPL; }
  STDMETHODIMP GetStatus(TF_STATUS *) override { return E_NOTIMPL; }
  STDMETHODIMP GetProperty(REFGUID, ITfProperty **) override { return E_NOTIMPL; }
  STDMETHODIMP GetAppProperty(REFGUID, ITfReadOnlyProperty **) override { return E_NOTIMPL; }
  STDMETHODIMP TrackProperties(const GUID **, ULONG, const GUID **, ULONG,
                               ITfReadOnlyProperty **) override { return E_NOTIMPL; }
  STDMETHODIMP EnumProperties(IEnumTfProperties **) override { return E_NOTIMPL; }
  STDMETHODIMP CreateRangeBackup(TfEditCookie, ITfRange *, ITfRangeBackup **) override {
    return E_NOTIMPL;
  }

private:
  Document *document_;
};

class ThreadManager final : public TestCom<ITfThreadMgr> {
public:
  ITfDocumentMgr *focused = nullptr;
  STDMETHODIMP GetFocus(ITfDocumentMgr **out) override { return get(focused, out); }
  STDMETHODIMP Activate(TfClientId *) override { return E_NOTIMPL; }
  STDMETHODIMP Deactivate() override { return E_NOTIMPL; }
  STDMETHODIMP CreateDocumentMgr(ITfDocumentMgr **) override { return E_NOTIMPL; }
  STDMETHODIMP EnumDocumentMgrs(IEnumTfDocumentMgrs **) override { return E_NOTIMPL; }
  STDMETHODIMP SetFocus(ITfDocumentMgr *) override { return E_NOTIMPL; }
  STDMETHODIMP AssociateFocus(HWND, ITfDocumentMgr *, ITfDocumentMgr **) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP IsThreadFocus(BOOL *) override { return E_NOTIMPL; }
  STDMETHODIMP GetFunctionProvider(REFCLSID, ITfFunctionProvider **) override { return E_NOTIMPL; }
  STDMETHODIMP EnumFunctionProviders(IEnumTfFunctionProviders **) override { return E_NOTIMPL; }
  STDMETHODIMP GetGlobalCompartment(ITfCompartmentMgr **) override { return E_NOTIMPL; }
};

class Composition final : public TestCom<ITfComposition> {
public:
  STDMETHODIMP GetRange(ITfRange **) override { return E_NOTIMPL; }
  STDMETHODIMP ShiftStart(TfEditCookie, ITfRange *) override { return E_NOTIMPL; }
  STDMETHODIMP ShiftEnd(TfEditCookie, ITfRange *) override { return E_NOTIMPL; }
  STDMETHODIMP EndComposition(TfEditCookie) override { return E_NOTIMPL; }
};

struct Field {
  Document document;
  Context context{document};
};

class RecordingBackend final : public Backend {
public:
  bool compose = false;
  std::size_t peak = 0;
  std::set<std::uint64_t> live;
  std::vector<std::pair<std::uint64_t, char>> calls;

  bool bind(Binding binding) override {
    const bool inserted = live.insert(binding.context).second;
    if (live.size() > peak)
      peak = live.size();
    return inserted;
  }
  bool reset(Binding binding) override {
    calls.emplace_back(binding.context, 'r');
    return live.contains(binding.context);
  }
  void unbind(Binding binding) override {
    calls.emplace_back(binding.context, 'u');
    require(live.erase(binding.context) == 1, "unbound a context that was not live");
  }
  bool healthy() const override { return true; }
  std::uint64_t session_id() const override { return 1; }
  BackendBatch send(const BackendStimulus &input) override {
    require(live.contains(input.binding.context), "key reached an unbound context");
    BackendBatch batch{session_id(), input.binding, input.stimulus_id,
                       compose ? BackendBatch::Disposition::Consumed
                               : BackendBatch::Disposition::Forward};
    if (compose)
      batch.operations.emplace_back(BackendOperation::Type::SetPreedit, "n");
    return batch;
  }
};

struct Fixture {
  RecordingBackend backend;
  ThreadManager thread;
  std::vector<std::unique_ptr<Field>> fields;
  ContextRegistry registry;
  std::vector<std::string_view> reasons;
  const ContextRegistry::Teardown teardown = [&](ContextEntry &entry, const char *reason) {
    reasons.emplace_back(reason);
    const auto reset = entry.semantic.flush_backend_reset(ResetSource::Evict);
    require(reset.issued && reset.ok, "eviction did not reset the live binding");
    entry.semantic.destroy();
    ++entry.generation;
  };

  Field &field() {
    fields.push_back(std::make_unique<Field>());
    return *fields.back();
  }

  ContextEntry &resolve(Field &field) {
    thread.focused = &field.document;
    auto *entry = registry.resolve(&field.context, &thread, &backend, teardown);
    require(entry && entry->semantic.semantic_ready(), "context failed to bind");
    return *entry;
  }

  SemanticDecision key(ContextEntry &entry, bool compose = false) {
    backend.compose = compose;
    return entry.semantic.begin_key(translate_key('N', false, false, false, 'n'), true);
  }
};

void churn() {
  Fixture fixture;
  auto &dirty = fixture.field();
  auto &first = fixture.resolve(dirty);
  require(fixture.key(first, true).frontend.size() == 1, "dirty field received no preedit");
  require(!first.semantic.core().records().empty(), "dirty field retained no owned key");

  // 160 different document stacks, with one key per field and no pop notification.
  for (int i = 1; i < 160; ++i) {
    if (i == 9) {
      fixture.registry.touch_top(&fixture.fields[1]->document);
      fixture.resolve(*fixture.fields[2]);
    }
    auto &entry = fixture.resolve(fixture.field());
    const auto decision = fixture.key(entry, i == 159);
    if (i < 159) {
      require(decision.route == SemanticDecision::Route::Pass && entry.semantic.finish_pass(),
              "the field did not settle its key");
    } else {
      require(decision.frontend.size() == 1 &&
                  decision.frontend[0].operation.type == BackendOperation::Type::SetPreedit &&
                  decision.frontend[0].operation.text == "n",
              "last context did not compose");
    }
    if (i == 9) {
      require(fixture.registry.find_entry(&fixture.fields[1]->context), "focus did not refresh LRU");
      require(fixture.registry.find_entry(&fixture.fields[2]->context), "resolve did not refresh LRU");
      require(!fixture.registry.find_entry(&fixture.fields[3]->context), "wrong LRU victim");
      require(fixture.fields[3]->context.references == 1 &&
                  fixture.fields[3]->document.references == 1,
              "eviction retained COM references");
    }
    require(fixture.registry.size() <= 9 + 1, "registry exceeded focused plus eight plus dirty");
    require(fixture.backend.peak <= 9 + 1, "live binds exceeded focused plus eight plus dirty");
    require(fixture.backend.live.size() == fixture.registry.size(), "a live bind leaked");
    require(fixture.registry.find_entry(&dirty.context), "LRU evicted a dirty context");
  }
  require(fixture.reasons.size() >= 150, "did not cause sustained eviction");
  require(fixture.backend.calls.size() == fixture.reasons.size() * 2, "missing lifecycle operations");
  for (std::size_t i = 0; i < fixture.reasons.size(); ++i) {
    const auto [cid, call] = fixture.backend.calls[2 * i];
    require(fixture.reasons[i] == "lru" && call == 'r' &&
                fixture.backend.calls[2 * i + 1] == std::pair{cid, 'u'},
            "eviction did not reset then unbind the same context");
  }
}

void async_eviction() {
  Fixture fixture;
  auto &old = fixture.field();
  auto &entry = fixture.resolve(old);
  entry.async_in_flight = true;
  entry.layout_reprobe_pending = true;
  const auto generation = entry.generation;
  const auto cid = entry.semantic.context_id();
  const auto held = fixture.registry.hold_entry(&entry);
  require(held && fixture.registry.find_entry_alive(held.get(), generation) == held.get(),
          "the session could not resolve its live entry");
  for (int i = 0; i < 9; ++i)
    fixture.resolve(fixture.field());

  require(!fixture.registry.find_entry(&old.context), "async flags prevented LRU eviction");
  require(!fixture.registry.find_entry_alive(held.get(), generation),
          "a late session can still resolve the evicted entry");
  require(fixture.reasons == std::vector<std::string_view>{"lru"}, "expected one LRU eviction");
  require(fixture.backend.calls == std::vector<std::pair<std::uint64_t, char>>{{cid, 'r'}, {cid, 'u'}},
          "LRU victim was not reset then unbound");
}

void eviction_blocked() {
  constexpr char log[] = "tsf-context-registry-blocked.log";
  require(SetEnvironmentVariableA("FUSION_TSF_LOG", log) &&
              SetEnvironmentVariableA("FUSION_TSF_DIAGNOSTICS", "1"),
          "could not configure diagnostics");
  Composition composition;
  Fixture fixture;
  auto &queued = fixture.resolve(fixture.field());
  const auto queued_key = fixture.key(queued, true);
  require(queued_key.frontend.size() == 1, "missing frontend callback");
  queued.semantic.enqueue_state(queued_key.frontend.front().key, "n");
  require(queued.semantic.pending().size() == 1, "fixture failed to queue frontend work");

  auto &recorded = fixture.resolve(fixture.field());
  require(fixture.key(recorded, true).frontend.size() == 1 &&
              recorded.semantic.core().records().size() == 1,
          "fixture failed to retain an owned key");

  auto &cleanup = fixture.resolve(fixture.field());
  cleanup.cleanup.retain(cleanup.generation, &composition);
  require(cleanup.cleanup.pending(), "fixture failed to retain cleanup intent");

  for (int i = 0; i < 6; ++i) {
    auto &entry = fixture.resolve(fixture.field());
    composition.AddRef();
    entry.composition = &composition;
  }

  // Leave the last composition focused and admit a background context. The focused entry
  // must not be included in the composition count, even though it also blocks eviction.
  auto &incoming = fixture.field();
  require(fixture.registry.resolve(&incoming.context, &fixture.thread, &fixture.backend,
                                   fixture.teardown),
          "dirty entries prevented creation below the hard limit");
  require(fixture.registry.size() == 10 && fixture.reasons.empty() &&
              fixture.backend.calls.empty(),
          "an entry with real work or a live composition was evicted");
  std::ifstream input(log);
  const std::string contents((std::istreambuf_iterator<char>(input)), {});
  require(contents.find("ENTRY_EVICT_BLOCKED reason=no-clean entries=9 records=2 audit=1 "
                        "pending=1 composition=5 cleanup=1") != std::string::npos,
          "blocked diagnostic did not report the per-condition non-focused counts");
}

void dead() {
  Fixture fixture;
  auto &old = fixture.field();
  auto &entry = fixture.resolve(old);
  const auto cid = entry.semantic.context_id();
  entry.async_in_flight = true;
  const auto held = fixture.registry.hold_entry(&entry);
  old.document.member = nullptr; // GetDocumentMgr still succeeds. The stack omits this context.
  fixture.resolve(fixture.field());
  require(fixture.registry.size() == 1 && !fixture.registry.find_entry(&old.context),
          "detached context survived creation");
  require(held && held->context == nullptr && held->document_mgr == nullptr && !held->identity &&
              old.context.references == 1 && old.document.references == 1,
          "a late edit session still retains the evicted TSF context");
  require(fixture.reasons == std::vector<std::string_view>{"dead"}, "missing dead sweep");
  require(fixture.backend.calls == std::vector<std::pair<std::uint64_t, char>>{{cid, 'r'}, {cid, 'u'}},
          "dead sweep did not reset then unbind");
}
} // namespace

int main(int argc, char **argv) {
  try {
    require(argc == 2, "mode required");
    if (std::string_view(argv[1]) == "churn")
      churn();
    else if (std::string_view(argv[1]) == "dead")
      dead();
    else if (std::string_view(argv[1]) == "async_eviction")
      async_eviction();
    else if (std::string_view(argv[1]) == "eviction_blocked")
      eviction_blocked();
    else
      require(false, "unknown mode");
    return 0;
  } catch (const std::exception &error) {
    std::fprintf(stderr, "FAIL %s\n", error.what());
    return 1;
  }
}
