#include "stage4b_test_detail.hpp"

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <cstdlib>
#include <memory>
#include <set>
#include <vector>

namespace stage4b::detail {
namespace {

// ---------------------------------------------------------------------------
// hostprocess: the real FusionHost.exe process, the real Fcitx backend and the
// real IPC client. The test owns the Host process, so it can terminate and
// restart it exactly as an operator would, and the same client/controller pair
// must reconnect, rebind and keep working.
// ---------------------------------------------------------------------------

std::wstring executable_directory() {
  wchar_t path[MAX_PATH] = {};
  const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
  if (length == 0 || length >= MAX_PATH)
    return {};
  const std::wstring value(path, length);
  const auto slash = value.find_last_of(L'\\');
  return slash == std::wstring::npos ? std::wstring() : value.substr(0, slash);
}

// Supply the switch to the spawned Host only. Preserve CTest's scratch
// environment and the drive-current-directory entries.
std::vector<wchar_t> host_environment() {
  std::unique_ptr<wchar_t, decltype(&FreeEnvironmentStringsW)> inherited(
      GetEnvironmentStringsW(), FreeEnvironmentStringsW);
  if (!inherited)
    return {};
  constexpr wchar_t key[] = L"FUSION_FCITX_SKIP_USER_PATH=";
  std::vector<std::wstring> entries;
  for (auto *entry = inherited.get(); *entry; entry += std::wcslen(entry) + 1) {
    if (_wcsnicmp(entry, key, std::size(key) - 1) != 0)
      entries.emplace_back(entry);
  }
  entries.emplace_back(std::wstring(key) + L"1");
  std::ranges::sort(entries, [](const std::wstring &left, const std::wstring &right) {
    return _wcsicmp(left.c_str(), right.c_str()) < 0;
  });
  std::vector<wchar_t> block;
  for (const auto &entry : entries)
    block.insert(block.end(), entry.c_str(), entry.c_str() + entry.size() + 1);
  block.push_back(L'\0');
  return block;
}

class HostProcess {
public:
  HostProcess(std::wstring executable, std::wstring pipe)
      : executable_(std::move(executable)), pipe_(std::move(pipe)) {}

  ~HostProcess() { kill(); }

  bool start() {
    kill();
    std::wstring command = L"\"" + executable_ + L"\" --pipe-name " + pipe_;
    std::vector<wchar_t> mutable_command(command.begin(), command.end());
    mutable_command.push_back(L'\0');
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    // No handle inheritance: the child must never hold a duplicate of a test
    // pipe handle, otherwise the Host's death would not close the transport.
    auto environment = host_environment();
    if (environment.empty() ||
        !CreateProcessW(executable_.c_str(), mutable_command.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, environment.data(),
                        nullptr, &startup, &info))
      return false;
    CloseHandle(info.hThread);
    process_ = info.hProcess;
    return true;
  }

  bool running() const {
    if (process_ == nullptr)
      return false;
    DWORD code = 0;
    return GetExitCodeProcess(process_, &code) && code == STILL_ACTIVE;
  }

  void kill() {
    if (process_ == nullptr)
      return;
    if (running()) {
      TerminateProcess(process_, 1);
      WaitForSingleObject(process_, 10000);
    }
    CloseHandle(process_);
    process_ = nullptr;
  }

private:
  std::wstring executable_;
  std::wstring pipe_;
  HANDLE process_ = nullptr;
};

// Settles one ordered frontend dispatch the way the TSF edit sessions do and
// returns the text committed by it.
std::string settle_frontend(SemanticController &controller, const SemanticDecision &decision) {
  std::string committed;
  for (const auto &work : decision.frontend) {
    if (work.operation.type == BackendOperation::Type::CommitText) {
      committed += work.operation.text;
      auto ticket = controller.open_effect(work.key);
      require(ticket.has_value(), "real Fcitx effect ticket");
      require(controller.settle_effect(*ticket, EditResult::AppliedReadback) == Result::Accepted,
              "real Fcitx effect settled");
    } else if (work.operation.type == BackendOperation::Type::SetPreedit) {
      require(controller.settle_state(work.key, EditResult::AppliedReadback) == Result::Accepted,
              "real Fcitx state settled");
    }
  }
  return committed;
}

// Types "nihao" and commits it with Space through the real engine.
std::string type_nihao_and_commit(SemanticController &controller) {
  for (char character : std::string("nihao")) {
    const SemanticDecision decision = controller.begin_key(physical(character), true);
    require(decision.route != SemanticDecision::Route::FailOpen &&
                decision.route != SemanticDecision::Route::CancelledRecovery,
            "real Fcitx served every Pinyin key");
    (void)settle_frontend(controller, decision);
  }
  const SemanticDecision commit = controller.begin_key(space_key(), true);
  require(commit.route != SemanticDecision::Route::FailOpen, "real Fcitx served the commit key");
  return settle_frontend(controller, commit);
}

// One key of the traced sequence: its routing decision and the ordered callbacks
// the real engine produced for it.
struct KeyTrace {
  std::string label;
  SemanticDecision::Route route = SemanticDecision::Route::FailOpen;
  bool eaten = false;
  bool forward = false;
  bool reached_engine = false; // a batch came back from the (possibly new) incarnation
  std::string preedit;
  std::string committed;
};

// Drives "nihao" + Space and reports the per-key execution path plus the text an
// application would actually end up with: forwarded (definitely-not-written)
// physical characters followed by the committed text of the engine callbacks.
std::vector<KeyTrace> trace_nihao_and_commit(SemanticController &controller,
                                             std::string &visible_text) {
  std::vector<KeyTrace> traces;
  std::string keys = "nihao";
  keys.push_back(' ');
  for (char character : keys) {
    const bool is_space = character == ' ';
    const SemanticDecision decision =
        controller.begin_key(is_space ? space_key() : physical(character), true);
    KeyTrace trace;
    trace.label = is_space ? "space" : std::string(1, character);
    trace.route = decision.route;
    trace.eaten = decision.eaten;
    trace.forward = decision.forward;
    trace.reached_engine = decision.backend_session_id != 0;
    std::string committed = settle_frontend(controller, decision);
    for (const auto &work : decision.frontend) {
      if (work.operation.type == BackendOperation::Type::SetPreedit)
        trace.preedit = work.operation.text;
    }
    trace.committed = committed;
    // What the application sees: a forwarded physical character is delivered to
    // the application unchanged; a commit inserts the engine's text.
    if (decision.forward && decision.route == SemanticDecision::Route::Pass && !is_space)
      visible_text += character;
    visible_text += committed;
    traces.push_back(std::move(trace));
  }
  return traces;
}

void print_traces(const char *label, const std::vector<KeyTrace> &traces,
                  const std::string &visible_text) {
  std::printf("[%s] per-key execution path:\n", label);
  for (const auto &trace : traces) {
    std::printf("  key=%-5s route=%-17d eaten=%d forward=%d engine=%d preedit=\"%s\" "
                "commit=\"%s\"\n",
                trace.label.c_str(), static_cast<int>(trace.route), trace.eaten ? 1 : 0,
                trace.forward ? 1 : 0, trace.reached_engine ? 1 : 0, trace.preedit.c_str(),
                trace.committed.c_str());
  }
  std::printf("[%s] application-visible text: \"%s\"\n", label, visible_text.c_str());
}

} // namespace

int test_host_process() {
  if (std::getenv("FUSION_STAGE4B_SKIP_HOST_PROCESS")) {
    std::printf("SKIP stage4b hostprocess (FUSION_STAGE4B_SKIP_HOST_PROCESS set)\n");
    return FUSION_STAGE4B_SKIP_CODE;
  }
  const std::wstring executable = executable_directory() + L"\\FusionHost.exe";
  if (GetFileAttributesW(executable.c_str()) == INVALID_FILE_ATTRIBUTES) {
    std::printf("SKIP stage4b hostprocess (FusionHost.exe not built next to the test)\n");
    return FUSION_STAGE4B_SKIP_CODE;
  }

  const auto name = pipe_name(L"hostprocess-real");
  IpcBackend client(name);
  HostProcess host(executable, name);

  require(host.start(), "real FusionHost.exe started");
  require(wait_for_host_pipe(name, kWait), "real FusionHost.exe listens");
  require(connect_with_retry(client, kWait), "connect to the real Host");
  const Binding binding{31, 1, 1};
  require(client.bind(binding), "bind against the real Host");
  auto controller = std::make_unique<SemanticController>(911, 65, client, 1);
  require(controller->semantic_ready(), "semantic readiness against the real Host");
  require(type_nihao_and_commit(*controller) == "你好",
          "real Fcitx composition and commit before the Host failure");
  const std::uint64_t incarnation_before = client.incarnation();

  // Terminate the Host exactly as an operator would while the IME is idle.
  host.kill();
  require(wait_until([&] { return !host.running(); }, kWait), "the Host process terminated");
  observe_transport_loss(client, binding);
  require(!controller->semantic_ready(), "the Host failure fences semantic readiness");
  // T eligibility is key-class only: an application that consults T must still
  // deliver K, where the bounded reconnect and rebind run.
  require(controller->routes_key(physical('n')),
          "T eligibility of a Pinyin key must not depend on semantic readiness");
  require(!controller->routes_key(unrouted_pass_key()), "an unrouted key stays ineligible");

  require(host.start(), "real FusionHost.exe restarted");
  require(wait_for_host_pipe(name, kWait), "the restarted Host listens");
  require(type_nihao_and_commit(*controller) == "你好",
          "real Fcitx composition and commit after the reconnect");
  require(client.incarnation() != incarnation_before,
          "a restarted Host process is a different incarnation");
  require(client.healthy(), "the reconnected link is healthy");
  host.kill();
  std::printf("PASS stage4b hostprocess\n");
  return 0;
}

// The exact real-smoke sequence: the Host dies *silently* (nothing detects it),
// it is restarted, and the operator types "nihao" + Space with no intervening
// probe. This is the case the manual smoke hit; it is traced, not asserted away.
int test_silent_death_sequence() {
  if (std::getenv("FUSION_STAGE4B_SKIP_HOST_PROCESS")) {
    std::printf("SKIP stage4b silentdeath (FUSION_STAGE4B_SKIP_HOST_PROCESS set)\n");
    return FUSION_STAGE4B_SKIP_CODE;
  }
  const std::wstring executable = executable_directory() + L"\\FusionHost.exe";
  if (GetFileAttributesW(executable.c_str()) == INVALID_FILE_ATTRIBUTES) {
    std::printf("SKIP stage4b silentdeath (FusionHost.exe not built next to the test)\n");
    return FUSION_STAGE4B_SKIP_CODE;
  }

  const auto name = pipe_name(L"silent-death-real");
  IpcBackend client(name);
  HostProcess host(executable, name);
  require(host.start(), "silentdeath host started");
  require(wait_for_host_pipe(name, kWait), "silentdeath host listens");
  require(connect_with_retry(client, kWait), "silentdeath connect");
  const Binding binding{33, 1, 1};
  require(client.bind(binding), "silentdeath bind");
  auto controller = std::make_unique<SemanticController>(913, 65, client, 1);
  require(controller->semantic_ready(), "silentdeath readiness");
  std::string before_text;
  (void)trace_nihao_and_commit(*controller, before_text);
  require(before_text == "你好", "baseline commit before the silent death");
  const std::uint64_t incarnation_before = client.incarnation();
  const std::uint64_t generation_before = client.link_status().connection_generation;

  // Silent death + restart, with NO request in between: exactly what the manual
  // smoke does when the operator restarts the Host and then types.
  host.kill();
  require(wait_until([&] { return !host.running(); }, kWait), "silentdeath host terminated");
  require(host.start(), "silentdeath host restarted");
  require(wait_for_host_pipe(name, kWait), "the restarted silentdeath host listens");

  std::string visible;
  const std::vector<KeyTrace> traces = trace_nihao_and_commit(*controller, visible);
  print_traces("silentdeath: type immediately after the restart", traces, visible);

  // What the implementation does, stated as the regression contract. It used to be that the
  // first physical key could not be proven to have reached any Host, so it stayed caller-owned
  // and was forwarded (Stage 4A boundary). That rule loses the key in exactly the applications
  // this round is about: a window that honours OnTestKeyDown alone never delivers a key the
  // shell claimed in T, so "hand it back" means "it never arrives" (R53, Notepad++). The shell
  // therefore delivers the character itself — once, the same character the Linux frontend would
  // have passed on — and the following key reconnects to the new incarnation and is served from
  // its fresh state. Owner decision, 2026-10-30.
  require(!traces.empty() && !traces.front().forward && traces.front().eaten,
          "the first key after a silent death is delivered, not handed back");
  require(traces.front().committed == "n", "the first printable key commits exactly its character");
  require(!traces[1].forward && traces[1].eaten, "the second key reaches the new incarnation");
  require(client.incarnation() != incarnation_before, "a new incarnation is established");
  require(client.link_status().connection_generation == generation_before + 1,
          "exactly one new connection generation");
  require(controller->semantic_ready(), "semantic readiness is re-established");
  require(visible.rfind("n", 0) == 0, "the application received the delivered prefix");
  require(visible.find("n", 1) == std::string::npos,
          "the first key appears exactly once: no duplicate, no loss");
  require(visible.size() > 1, "the new incarnation committed the remaining input");

  // Phase 2: the operational sequence that actually re-establishes the link. A
  // silent death is learned from the first operation, which is therefore forwarded;
  // only the NEXT operation reconnects. One key can never both detect and
  // re-establish, so an expectation of reconnection after a single key is wrong.
  host.kill();
  require(wait_until([&] { return !host.running(); }, kWait), "silentdeath host terminated again");
  require(host.start(), "silentdeath host restarted again");
  require(wait_for_host_pipe(name, kWait), "the restarted host listens again");

  const std::uint64_t incarnation_stale = client.incarnation();
  const std::uint64_t generation_stale = client.link_status().connection_generation;

  // A character-less key, deliberately: this phase is about the link lifecycle, and R53's
  // delivery rule is about printable keys only — Phase 1 above is where that rule is asserted.
  // Keeping this key character-less leaves every assertion below about detection alone.
  const SemanticDecision detect =
      controller->begin_key(translate_key(kVkReturn, false, false, false), true);
  std::printf("  [detection key] route=%d eaten=%d forward=%d ops=%zu link_state=%d\n",
              static_cast<int>(detect.route), detect.eaten ? 1 : 0, detect.forward ? 1 : 0,
              detect.operation_count, static_cast<int>(client.link_status().state));
  require(detect.forward && !detect.eaten, "the detection key is forwarded to the application");
  require(detect.operation_count == 0, "the detection key produced no engine callback");
  require(client.link_status().state == LinkState::Disconnected, "detection drops the dead link");
  require(client.incarnation() == incarnation_stale, "detection alone does not reconnect");
  require(!controller->semantic_ready(), "detection alone is not semantic readiness");

  const SemanticDecision reestablish = controller->begin_key(space_key(), true);
  std::printf("  [reconnect key] route=%d eaten=%d forward=%d ops=%zu link_state=%d\n",
              static_cast<int>(reestablish.route), reestablish.eaten ? 1 : 0,
              reestablish.forward ? 1 : 0, reestablish.operation_count,
              static_cast<int>(client.link_status().state));
  // The engine may answer a forwarded key with no callback at all (a Space with an
  // empty preedit is disposition Forward with zero operations), so the reconnect is
  // asserted on the link identity, and the functional proof is the complete
  // composition traced below.
  require(client.link_status().state == LinkState::Established, "the next key reconnects");
  require(client.incarnation() != incarnation_stale, "a new incarnation is established");
  require(client.link_status().connection_generation == generation_stale + 1,
          "exactly one new connection generation");
  require(controller->semantic_ready(), "semantic readiness is re-established");
  (void)settle_frontend(*controller, reestablish);

  // This is the other restart shape: the incarnation moved before the key was typed, so
  // fence_previous_incarnation() reset the cached mode and the shell has no fact to refuse on.
  // The first key is therefore admitted, and the text below is the proof that it arrives
  // exactly once — nothing lost, nothing doubled.
  require(controller->engine_has_work_for(translate_key('n', false, false, false)),
          "the first key after the cached mode was reset is refused");

  std::string visible_primed;
  const std::vector<KeyTrace> primed = trace_nihao_and_commit(*controller, visible_primed);
  print_traces("silentdeath: detected, then re-established, then type", primed, visible_primed);
  require(!primed.front().forward, "after re-establishment the first key reaches the engine");
  require(visible_primed == "你好",
          "with the link re-established the composition commits exactly 你好");

  host.kill();
  std::printf("PASS stage4b silentdeath (traced, see the per-key paths above)\n");
  return 0;
}

// Codex P2, the integration half: the Host restarts, a *second* context reconnects the shared
// backend to the new incarnation, and the first context — which never dispatched in between and
// therefore never reached fence_previous_incarnation() — must keep working. The discriminating
// case (a context that cached "off" from the old Host) cannot be produced here: this Host runs
// without a user profile, so it has no lone-Shift binding, and a modified toggle key is refused
// by routes_key before it is dispatched. That case is the unit test in stage3c, which moves the
// link identity under a controllable backend.
int test_stale_cache_across_host_change() {
  if (std::getenv("FUSION_STAGE4B_SKIP_HOST_PROCESS")) {
    std::printf("SKIP stage4b stalecache (FUSION_STAGE4B_SKIP_HOST_PROCESS set)\n");
    return FUSION_STAGE4B_SKIP_CODE;
  }
  const std::wstring executable = executable_directory() + L"\\FusionHost.exe";
  if (GetFileAttributesW(executable.c_str()) == INVALID_FILE_ATTRIBUTES) {
    std::printf("SKIP stage4b stalecache (FusionHost.exe not built next to the test)\n");
    return FUSION_STAGE4B_SKIP_CODE;
  }

  const auto name = pipe_name(L"stale-cache-real");
  IpcBackend client(name);
  HostProcess host(executable, name);
  require(host.start(), "stalecache host started");
  require(wait_for_host_pipe(name, kWait), "stalecache host listens");
  require(connect_with_retry(client, kWait), "stalecache connect");
  const Binding binding_a{34, 1, 1};
  require(client.bind(binding_a), "stalecache bind A");
  SemanticController a(914, 65, client, 1);
  require(a.semantic_ready(), "stalecache readiness A");
  std::string a_text;
  (void)trace_nihao_and_commit(a, a_text);
  require(a_text == "你好", "stalecache baseline commit A");

  const std::uint64_t incarnation_before = client.incarnation();
  const std::uint64_t generation_before = client.link_status().connection_generation;

  // The Host restarts. Context B is the one that reconnects the shared backend to the new
  // incarnation — A never dispatches in between, so nothing clears what it learned.
  host.kill();
  require(wait_until([&] { return !host.running(); }, kWait), "stalecache host terminated");
  require(host.start(), "stalecache host restarted");
  require(wait_for_host_pipe(name, kWait), "the restarted stalecache host listens");
  SemanticController b(915, 65, client, 1);
  std::string b_text;
  (void)trace_nihao_and_commit(b, b_text);
  require(b_text == "你好", "the second context reconnected to the new Host");
  require(client.incarnation() != incarnation_before, "the restart is a new incarnation");
  require(client.link_status().connection_generation != generation_before,
          "the restart is a new connection generation");

  // Back in A, on a link that moved without it: the key is claimed, reaches the new engine and
  // the word composes with it, so nothing is lost or doubled.
  const auto letter = physical('n');
  const bool claimed = a.engine_has_work_for(letter);
  std::printf("  [stale cache] A letter claimed=%d (incarnation %llu -> %llu, generation %llu -> "
              "%llu)\n",
              claimed ? 1 : 0, static_cast<unsigned long long>(incarnation_before),
              static_cast<unsigned long long>(client.incarnation()),
              static_cast<unsigned long long>(generation_before),
              static_cast<unsigned long long>(client.link_status().connection_generation));
  require(claimed, "A refused a key after another context moved the link");

  const SemanticDecision first = a.begin_key(letter, true);
  require(first.eaten && !first.frontend.empty() &&
              first.route != SemanticDecision::Route::CancelledRecovery,
          "the key after the Host change did not reach the new engine");
  require(settle_frontend(a, first).empty(), "the first key after the Host change committed text");

  std::string composed;
  for (char character : std::string("ihao")) {
    const SemanticDecision decision = a.begin_key(physical(character), true);
    require(decision.route != SemanticDecision::Route::CancelledRecovery,
            "the rest of the word did not reach the engine");
    composed += settle_frontend(a, decision);
  }
  const SemanticDecision commit = a.begin_key(space_key(), true);
  require(commit.route != SemanticDecision::Route::CancelledRecovery, "the commit key");
  composed += settle_frontend(a, commit);
  std::printf("  [stale cache] A composed=[%s]\n", composed.c_str());
  require(composed == "你好", "the word after the Host change is not exactly 你好");

  host.kill();
  std::printf("PASS stage4b stalecache\n");
  return 0;
}

} // namespace stage4b::detail
