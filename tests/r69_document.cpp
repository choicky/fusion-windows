#include "tsf_edit_fixture.hpp"
#include "tsf/candidate_view.hpp"
#include "ipc/ipc_backend.hpp"
#include "tray/recovery.hpp"
#include "r53_transport.hpp"

#include <filesystem>
#include <fstream>

namespace fusion::test {
namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;

struct PrivateHost {
  std::wstring scope = L"r69-" + std::to_wstring(GetCurrentProcessId());
  std::wstring pipe = L"\\\\.\\pipe\\FusionHost-" + scope;
  fs::path scratch = fs::temp_directory_path() / (scope + L"-" + std::to_wstring(GetTickCount64()));
  HANDLE process = nullptr;
  DWORD pid = 0;

  PrivateHost() {
    require(fs::create_directory(scratch), "private directory");
    require(SetEnvironmentVariableW(L"LOCALAPPDATA", scratch.c_str()) &&
            SetEnvironmentVariableW(L"FUSION_FCITX_SKIP_USER_PATH", L"1") &&
            SetEnvironmentVariableW(L"FUSION_TSF_DIAGNOSTICS", L"0") &&
            SetEnvironmentVariableW(L"FUSION_HOST_DIAGNOSTICS", L"1"), "private environment");
  }
  ~PrivateHost() { kill(); }
  void kill() {
    if (process) {
      TerminateProcess(process, 1);
      WaitForSingleObject(process, 10000);
      CloseHandle(process);
      process = nullptr;
    }
  }
  void start(ipc::IpcBackend &client, bool stall = false) {
    wchar_t path[MAX_PATH]{};
    const auto n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    require(n && n < MAX_PATH && !process, "private Host path");
    auto exe = fs::path(path).parent_path() / (stall ? L"FusionFaultHost.exe" : L"FusionHost.exe");
    auto command = L"\"" + exe.wstring() + L"\" --pipe-name " + pipe + L" --stop-event-scope " + scope;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION child{};
    require(CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                           nullptr, nullptr, &si, &child) != 0, "start private Host");
    CloseHandle(child.hThread);
    process = child.hProcess;
    pid = child.dwProcessId;
    for (int i = 0; i < 100; ++i) {
      if (client.ensure_link(100ms))
        return;
      Sleep(50);
    }
    throw std::runtime_error("connect to private Host");
  }

  void restart(ipc::IpcBackend &client, bool stalled) {
    using namespace tray;
    if (!stalled)
      kill();
    for (int i = 0; stalled && i < 100 && !unhealthy(scope, pid); ++i)
      Sleep(50);
    Recovery policy;
    auto action = policy.poll(0, pid, process != nullptr, unhealthy(scope, pid), false, false);
    require(action == (stalled ? Action::Unhealthy : Action::Exited), "restart trigger");
    if (stalled) {
      std::ifstream log(scratch / "fusion-host" / ("fusion-host-" + std::to_string(pid) + ".log"));
      std::string line;
      int fences = 0;
      while (std::getline(log, line))
        if (line.find("BACKEND_FENCED kind=key waited_ms=") != std::string::npos &&
            line.find("cause=timeout") != std::string::npos)
          ++fences;
      require(fences == 1 && unhealthy(scope, pid), "one fence and a latched event");
    }
    // No installed task, marker or stop event. The stub authorizes the
    // harness to replace only the process owned by this test.
    std::ofstream(scratch / "restart-host.ps1")
        << "param([switch]$Automatic, $Reason, $ObservedPid)\n"
        << "if ($Automatic -and $Reason -eq '" << (stalled ? "Unhealthy" : "Exited")
        << "' -and $ObservedPid -eq " << pid << ") {exit 37}; exit 1\n";
    RestartProcess child;
    require(child.launch(scratch.wstring(), action, pid), "launch stub");
    for (int i = 0; i < 200 && child.busy(); ++i)
      Sleep(50);
    require(!child.busy() && child.status() == 37, "stub command line and exit status");
    kill();
    (void)client.reset({31, 1, 1});
    start(client);
  }
};

struct OpenFlag final : TestCom<ITfCompartment> {
  bool open = true;
  STDMETHODIMP SetValue(TfClientId, const VARIANT *) override { return E_NOTIMPL; }
  STDMETHODIMP GetValue(VARIANT *value) override {
    VariantInit(value);
    value->vt = VT_I4;
    value->lVal = open;
    return S_OK;
  }
};

struct FocusManager final : ThreadManager, ITfCompartmentMgr {
  OpenFlag flag;
  STDMETHODIMP QueryInterface(REFIID iid, void **out) override {
    if (iid != __uuidof(ITfCompartmentMgr))
      return ThreadManager::QueryInterface(iid, out);
    return get<ITfCompartmentMgr>(this, reinterpret_cast<ITfCompartmentMgr **>(out));
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ThreadManager::AddRef(); }
  STDMETHODIMP_(ULONG) Release() override { return ThreadManager::Release(); }
  STDMETHODIMP GetCompartment(REFGUID key, ITfCompartment **out) override {
    return get<ITfCompartment>(key == GUID_COMPARTMENT_KEYBOARD_OPENCLOSE ? &flag : nullptr, out);
  }
  STDMETHODIMP ClearCompartment(TfClientId, REFGUID) override { return E_NOTIMPL; }
  STDMETHODIMP EnumCompartments(IEnumGUID **) override { return E_NOTIMPL; }
};

// Model a listed application. Both bindings see the same live Host state,
// but each TIP context keeps its own admission sample.
void pop_admission() {
  struct Listed final : Backend {
    bool chinese = false;
    bool bind(Binding) override { return true; }
    bool reset(Binding) override { return true; }
    void unbind(Binding) override {}
    bool healthy() const override { return true; }
    std::uint64_t session_id() const override { return 1; }
    BackendBatch send(const BackendStimulus &) override { throw std::logic_error("T sent a key"); }
    std::optional<EntryState> enter(Binding, EntryFacts) override {
      return EntryState{chinese, 0};
    }
  };
  Document document;
  EditingContext lower{document}, upper{document};
  FocusManager manager;
  manager.focused = &document;
  document.member = &lower;
  TextService service;
  auto backend = std::make_unique<Listed>();
  auto &application = *backend;
  service.fixture_backend(std::move(backend));
  service.fixture_focus(&manager);
  auto claimed = [&] {
    NeutralKeyboard keyboard;
    BOOL eaten = FALSE;
    service.OnTestKeyDown(document.member, 'A', 0, &eaten);
    return eaten != FALSE;
  };
  require(!claimed() && service.find_entry(&lower), "original binding in English");
  document.below = &lower;
  document.member = &upper;
  service.OnPushContext(&upper);
  application.chinese = true;
  require(claimed(), "pushed context in Chinese");
  document.member = &lower;
  document.below = nullptr;
  require(service.find_entry(&lower) != nullptr, "lower binding survived push");
  service.OnPopContext(&upper);
  const bool refreshed = claimed();
  service.Deactivate();
  require(refreshed, "pop must refresh exposed English admission before first letter");
}

void lazy_focus(PrivateHost &host) {
  pop_admission();
  struct Window {
    Document document;
    EditingContext context{document};
  };
  struct Client {
    Window windows[8];
    FocusManager manager;
    TextService service;
    ~Client() { service.Deactivate(); }
  };
  auto clients = std::make_unique<Client[]>(10);
  int bindings = 0;
  unsigned sessions = 0;
  for (int i = 0; i < 10; ++i) {
    auto &client = clients[i];
    auto ipc = std::make_unique<ipc::IpcBackend>(host.pipe);
    require(ipc->connect(2s), "connect idle client");
    client.service.fixture_backend(std::move(ipc));
    for (auto &window : client.windows) {
      client.manager.focused = &window.document;
      client.service.fixture_focus(&client.manager);
      bindings += client.service.find_entry(&window.context) != nullptr;
      sessions += window.context.session_requests;
    }
  }
  std::printf("80 visits, bindings=%d sessions=%u\n", bindings, sessions);
  require(bindings == 0 && sessions == 0, "focus must be lazy and request no edit session");
  ipc::IpcBackend typing(host.pipe);
  require(typing.connect(2s), "new client after focus churn");
  for (unsigned id = 1; id <= 64; ++id)
    require(typing.bind({id, 1, 1}), "all 64 engine contexts still available");
  BackendStimulus key{{1, 1, 1}, 1, BackendStimulus::Type::Character, 'n'};
  key.keysym = 'n';
  require(typing.send(key).disposition == BackendBatch::Disposition::Consumed, "new client types");
  for (unsigned id = 1; id <= 64; ++id)
    typing.unbind({id, 1, 1});
  auto &c = clients[0];
  auto &target = c.windows[7].context;
  NeutralKeyboard keyboard;
  BOOL eaten = FALSE;
  c.manager.flag.open = false;
  for (int i = 0; i < 5; ++i)
    c.service.OnTestKeyDown(&target, 'A', 0, &eaten);
  require(!eaten && target.session_requests == 0, "closed keys never probe");
  c.manager.flag.open = true;
  c.service.fixture_focus(&c.manager);
  for (auto vk : {UINT('3'), UINT(VK_LEFT), UINT(VK_RETURN)})
    c.service.OnTestKeyDown(&target, vk, 0, &eaten);
  require(!eaten && target.session_requests == 0, "focus and idle keys never probe");
  c.service.OnTestKeyDown(&target, 'A', 0, &eaten);
  require(eaten && target.session_requests == 1, "claimed key still probes");
}

void run(std::string_view test) {
  PrivateHost host;
  auto backend = std::make_unique<ipc::IpcBackend>(host.pipe);
  auto &client = *backend;
  const bool stall = test == "stall";
  host.start(client, stall);
  if (test == "lazy_focus")
    return lazy_focus(host);
  const auto old = client.incarnation();
  EditFixture f(std::move(backend));
  auto press = [&](unsigned vk) {
    return f.service.fixture_key(*f.entry, translate_key(vk, false, false, false,
                                                      vk == 'N' ? U'n' : 0));
  };
  auto &c = f.context;
  auto drain = [&] {
    for (int i = 0; i < 12; ++i)
      if (!c.grant_one())
        return;
    throw std::runtime_error("document pump failed to settle");
  };
  if (stall || test == "crash") {
    if (stall) {
      const Binding binding{31, 1, 1};
      require(client.bind(binding), "fault binding");
      const auto batch = client.send({binding, 1});
      require(measured_send_matches(batch, true), "post-write response timeout RPC accounting");
      require(batch.disposition == BackendBatch::Disposition::Reject &&
              !batch.transport_generated, "post-write timeout rejects");
    }
    host.restart(client, stall);
    require(client.incarnation() != old && press('N'), "new incarnation accepts next key");
    drain();
    require(f.entry->composition && c.store.text == L"prefixn", "next key composes");
    return;
  }

  f.start_old_preedit();
  c.store.text += L"|suffix";
  require(c.composed.start == 6 && c.composed.end == 9, "middle of document");
  host.kill();
  const bool moved = test.starts_with("moved");
  const bool sync = test.find("_sync_") != test.npos;
  const bool cancel = test.ends_with("termination");
  const bool letter = cancel || test.ends_with("letter");
  if (!test.starts_with("transport")) {
    (void)client.reset({31, 1, 1});
    if (moved) {
      host.start(client);
      require(client.incarnation() != old, "moved incarnation");
    }
  }
  c.refuse_sync = !sync;
  const bool eaten = press(letter ? 'N' : test.ends_with("enter") ? VK_RETURN : VK_TAB);
  require(eaten == (!sync || (letter && moved)), "pfEaten");
  if (!sync) {
    require(c.store.text == L"prefixold|suffix" && f.entry->cleanup.pending(), "stale barrier");
    if (moved)
      require(f.entry->semantic.pending().size() == (letter ? 1u : 0u),
              "only the fail-open character can be queued");
    if (!letter)
      require(f.entry->recovery.counts().eaten_waiting == 1, "CANCELLED_RECOVERY waiting");
  }
  if (cancel) {
    require(SUCCEEDED(f.service.OnCompositionTerminated(1, &c.composition)), "termination");
    const auto &records = f.entry->semantic.core().records();
    require(std::any_of(records.begin(), records.end(), [](const Record &record) {
      return record.terminal == Terminal::Cancelled;
    }), "cancelled terminal");
  }
  if (!sync && !cancel) {
    require(c.grant_one() && !f.entry->composition && c.store.text == L"prefix|suffix" &&
                c.store.selection_start == 6 && c.store.caret == 6 && !c.insertions,
            "cleanup before insertion at former preedit position");
  }
  drain();
  require(c.insertions == ((!sync && !cancel && letter) ? 1u : 0u), "selection write count");
  require(c.store.text == (cancel ? L"prefixold|suffix" : letter ? L"prefixn|suffix" : L"prefix|suffix"),
          "stale removal and exactly one delivery");
  require(bool(f.entry->composition) == (moved && sync && letter), "composition ownership");
  if (moved && !sync && !cancel) {
    c.refuse_sync = false;
    require(press('N'), "resume dispatch");
    drain();
    require(f.entry->composition && c.store.text == (letter ? L"prefixnn|suffix" : L"prefixn|suffix"),
            "fresh composition only on next key");
  }
}
} // namespace
} // namespace fusion::test

int main(int argc, char **argv) {
  if (argc != 2)
    return 2;
  // D1: tests never query the installed tray; the product default stays the real check.
  fusion::tsf::CandidateView::set_default_tray_bridge(fusion::tsf::CandidateView::no_tray_bridge());
  try {
    fusion::test::run(argv[1]);
    if (fusion::tsf::CandidateView::production_tray_lookup_count() != 0) {
      std::fprintf(stderr, "r69_document: test reached the production tray lookup\n");
      return 1;
    }
    return 0;
  } catch (const std::exception &error) {
    std::fprintf(stderr, "%s: %s\n", argv[1], error.what());
    return 1;
  }
}
