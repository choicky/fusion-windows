// R53 measurement: a long-run soak of the product Host with Fcitx user data disabled.
//
// Not a test and not a gate: it runs FusionHost.exe on its own pipe with several client
// connections typing at once, and records the series the reviewer asked for — memory, handles,
// threads and per-key round-trip latency.
//
// It never touches %APPDATA%\Fcitx5. Measured: this runtime does not honour
// FCITX_CONFIG_HOME/FCITX_DATA_HOME on Windows — a run with both pointing at a throwaway
// directory still wrote its learning data into the real %APPDATA%\Fcitx5 (2026-11-02, recorded
// in the R53 report). The only safe isolation this platform offers is
// FUSION_FCITX_SKIP_USER_PATH=1, which is what this harness sets and requires the Host to
// announce in host.log before a client connects. The engine then persists nothing, so the
// autosave / user-data-write series cannot be measured here at all.
//
// usage: soak <minutes> <clients> <outdir> [pipe-suffix] [--churn-every N]

#include "fusion/backend.hpp"
#include "fusion/ipc_protocol.hpp"
#include "fusion/fcitx_user_data_isolation.hpp"
#include "fusion/settings_protocol.hpp"
#include "ipc/ipc_backend.hpp"
#include "ipc/pipe_client.hpp"
#include "tsf/key_map.hpp"
#include "tsf/semantic.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace fusion;
using namespace fusion::tsf;

namespace {

constexpr std::chrono::milliseconds kWait{10000};
constexpr std::chrono::minutes kSamplePeriod{10};
constexpr std::chrono::minutes kChurnSamplePeriod{1};
std::atomic<unsigned long long> bind_refusals{0};

std::wstring executable_directory() {
  wchar_t path[MAX_PATH] = {};
  const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
  if (length == 0 || length >= MAX_PATH)
    return {};
  const std::wstring value(path, length);
  const auto slash = value.find_last_of(L'\\');
  return slash == std::wstring::npos ? std::wstring() : value.substr(0, slash);
}

std::wstring pipe_name(const wchar_t *suffix) {
  return std::wstring(L"\\\\.\\pipe\\FusionHost-soak-") + suffix;
}

bool wait_for_host_pipe(const std::wstring &name, std::chrono::milliseconds limit) {
  const auto deadline = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < deadline) {
    if (WaitNamedPipeW(name.c_str(), 1))
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return WaitNamedPipeW(name.c_str(), 1) != FALSE;
}

bool connect_with_retry(ipc::IpcBackend &client, std::chrono::milliseconds limit) {
  const auto deadline = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < deadline) {
    if (client.ensure_link(std::chrono::milliseconds(200)))
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return client.ensure_link(std::chrono::milliseconds(200));
}

class HostProcess {
public:
  HostProcess(std::wstring executable, std::wstring pipe, std::wstring log)
      : executable_(std::move(executable)), pipe_(std::move(pipe)), log_(std::move(log)) {}
  ~HostProcess() {
    kill();
    if (log_file_ != INVALID_HANDLE_VALUE)
      CloseHandle(log_file_);
  }

  bool start() {
    kill();
    // The Host's own stderr is the only place it says whether Fcitx user data is enabled, so
    // the soak keeps it: the DISABLED announcement is the proof the owner's data is untouched.
    if (log_file_ == INVALID_HANDLE_VALUE) {
      // The child must actually inherit this handle: passing it as hStdOutput/hStdError with
      // bInheritHandles=TRUE is not enough when CreateFileW was given null security attributes.
      SECURITY_ATTRIBUTES security{};
      security.nLength = sizeof(security);
      security.bInheritHandle = TRUE;
      security.lpSecurityDescriptor = nullptr;
      log_file_ = CreateFileW(log_.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, &security,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    std::wstring command = L"\"" + executable_ + L"\" --pipe-name " + pipe_;
    std::vector<wchar_t> mutable_command(command.begin(), command.end());
    mutable_command.push_back(L'\0');
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = log_file_;
    startup.hStdError = log_file_;
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(executable_.c_str(), mutable_command.data(), nullptr, nullptr, TRUE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info))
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

  struct Metrics {
    unsigned long long private_bytes = 0;
    unsigned long handles = 0;
    unsigned long threads = 0;
    bool valid = false;
  };

  Metrics sample() const {
    Metrics metrics;
    if (process_ == nullptr || !running())
      return metrics;
    PROCESS_MEMORY_COUNTERS_EX counters{};
    if (GetProcessMemoryInfo(process_, reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&counters),
                             sizeof(counters)))
      metrics.private_bytes = counters.PrivateUsage;
    DWORD handles = 0;
    if (GetProcessHandleCount(process_, &handles))
      metrics.handles = handles;
    const DWORD pid = GetProcessId(process_);
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot != INVALID_HANDLE_VALUE) {
      THREADENTRY32 entry{};
      entry.dwSize = sizeof(entry);
      if (Thread32First(snapshot, &entry)) {
        do {
          if (entry.th32OwnerProcessID == pid)
            ++metrics.threads;
        } while (Thread32Next(snapshot, &entry));
      }
      CloseHandle(snapshot);
    }
    metrics.valid = true;
    return metrics;
  }

private:
  std::wstring executable_;
  std::wstring pipe_;
  std::wstring log_;
  HANDLE log_file_ = INVALID_HANDLE_VALUE;
  HANDLE process_ = nullptr;
};

// One key's round-trip cost.
struct Sample {
  double micros = 0;
};

std::mutex samples_mutex;
std::vector<Sample> samples;

double percentile(std::vector<double> values, double fraction) {
  if (values.empty())
    return 0.0;
  std::sort(values.begin(), values.end());
  const std::size_t index = static_cast<std::size_t>(fraction * (values.size() - 1));
  return values[index];
}

// A settings read on its own connection: the Host serves one settings request per connection
// after a settings hello, and this is the read the settings window performs when it opens.
bool settings_read(const std::wstring &pipe) {
  ipc::PipeClient client(pipe);
  if (!client.connect(std::chrono::milliseconds(500)))
    return false;
  const auto hello = ipc::serialize_settings_hello(ipc::protocol_version,
                                                   ipc::settings_api_version);
  if (client.send_request(ipc::MessageType::SettingsHelloRequest, hello) !=
      ipc::WriteOutcome::Written)
    return false;
  if (!client.recv_response(std::chrono::milliseconds(2000)))
    return false;
  if (client.send_request(ipc::MessageType::SettingsGetSelectionRequest, {}) !=
      ipc::WriteOutcome::Written)
    return false;
  return client.recv_response(std::chrono::milliseconds(2000)).has_value();
}

// One client connection: its own backend, its own context, its own typing script.
class Client {
public:
  Client(std::wstring pipe, std::uint64_t context, std::uint32_t seed)
      : backend_(std::move(pipe), [](std::uint64_t) noexcept { ++bind_refusals; }),
        context_(context), random_(seed) {}

  bool start() {
    if (!connect_with_retry(backend_, kWait))
      return false;
    controller_ = std::make_unique<SemanticController>(context_, 128, backend_, 2);
    live_ = controller_->semantic_ready();
    return live_;
  }

  // Types one key and returns its round-trip cost in microseconds. The script is a realistic
  // mix rather than one repeated key: a word committed, a word abandoned, English letters,
  // punctuation, a candidate selection by number, and a page turn.
  double type_one_key() {
    const int step = static_cast<int>(step_++ % 40);
    KeyAction action = next_action(step);
    const auto began = std::chrono::steady_clock::now();
    const SemanticDecision decision = controller_->begin_key(action, true);
    settle(decision);
    const auto ended = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::micro>(ended - began).count();
  }

  bool healthy() const { return controller_ != nullptr && controller_->semantic_ready(); }
  bool live() const { return live_; }
  std::size_t contexts_started() const { return contexts_started_; }

  bool stop() {
    const bool established_before = backend_.link_status().state == LinkState::Established;
    if (controller_)
      controller_->destroy();
    controller_.reset();
    live_ = false;
    // Unbind is synchronous. A lost or invalid reply drops the link.
    return established_before && backend_.link_status().state == LinkState::Established;
  }

  bool rotate() {
    const bool dropped = stop();
    ++context_;
    const bool started = start();
    if (started)
      ++contexts_started_;
    return dropped && started;
  }

private:
  KeyAction next_action(int step) {
    // A word of pinyin, then Space, then a pause-like Escape; letters are the pinyin ones.
    static const char *const syllables[] = {"ni", "hao", "zhong", "wen", "shi", "jie"};
    if (step % 10 == 9) {
      // Every tenth key commits what is composing, or is a space when nothing is.
      return translate_key(kVkSpace, false, false, false);
    }
    if (step % 10 == 8) {
      // A candidate selection by number while a page is up; otherwise a digit that the engine
      // forwards, which is the digit path too.
      return translate_key('1' + (random_() % 3), false, false, false, '1');
    }
    if (step % 17 == 5)
      return translate_key(0xBC, false, false, false, U','); // punctuation
    if (step % 23 == 7)
      return translate_key(0xBE, false, false, false, U'.');
    if (step % 29 == 11) {
      // English: a letter typed while the engine is off is delivered by the fallback, and one
      // typed while it is on composes — both are the product's own behaviour, not a fault.
      const char letter = static_cast<char>('a' + (random_() % 26));
      return translate_key(static_cast<std::uint32_t>(letter), false, false, false, letter);
    }
    const std::string syllable = syllables[random_() % (sizeof(syllables) / sizeof(syllables[0]))];
    const char letter = syllable[random_() % syllable.size()];
    return translate_key(static_cast<std::uint32_t>(letter), false, false, false, letter);
  }

  void settle(const SemanticDecision &decision) {
    for (const auto &work : decision.frontend) {
      if (work.operation.type == BackendOperation::Type::CommitText) {
        auto ticket = controller_->open_effect(work.key);
        if (ticket)
          (void)controller_->settle_effect(*ticket, EditResult::AppliedReadback);
      } else if (work.operation.type == BackendOperation::Type::SetPreedit) {
        (void)controller_->settle_state(work.key, EditResult::AppliedReadback);
      }
    }
  }

  ipc::IpcBackend backend_;
  std::unique_ptr<SemanticController> controller_;
  std::uint64_t context_ = 0;
  std::uint64_t step_ = 0;
  std::size_t contexts_started_ = 1;
  bool live_ = false;
  std::mt19937 random_;
};

} // namespace

int main(int argc, char **argv) {
  if (argc < 4) {
    std::fprintf(stderr, "usage: soak <minutes> <clients> <outdir> [pipe-suffix] [--churn-every N]\n");
    return 2;
  }
  const int minutes = std::atoi(argv[1]);
  const int clients = std::atoi(argv[2]);
  const std::string out_dir = argv[3];
  std::wstring suffix = L"main";
  int option = 4;
  if (argc > option && std::strncmp(argv[option], "--", 2) != 0) {
    const std::string name = argv[option++];
    suffix.assign(name.begin(), name.end());
  }
  std::size_t churn_every = 0;
  if (argc > option) {
    if (argc - option != 2 || std::strcmp(argv[option], "--churn-every") != 0)
      return 2;
    const char *number = argv[option + 1];
    const char *end = number + std::strlen(number);
    const auto parsed = std::from_chars(number, end, churn_every);
    if (parsed.ec != std::errc{} || parsed.ptr != end || churn_every == 0)
      return 2;
  }
  if (minutes <= 0 || clients <= 0)
    return 2;

  // No user data: the only isolation this runtime offers (see the header). The Host must prove
  // it took effect before any client connects; the check is in the pure function beside this one.
  CreateDirectoryA(out_dir.c_str(), nullptr);
  SetEnvironmentVariableW(L"FUSION_FCITX_SKIP_USER_PATH", L"1");

  const std::wstring executable = executable_directory() + L"\\FusionHost.exe";
  if (GetFileAttributesW(executable.c_str()) == INVALID_FILE_ATTRIBUTES) {
    std::fprintf(stderr, "FAIL FusionHost.exe is not next to the soak binary\n");
    return 1;
  }
  const auto name = pipe_name(suffix.c_str());
  const std::wstring host_log(out_dir.begin(), out_dir.end());
  HostProcess host(executable, name, host_log + L"\\host.log");
  if (!host.start()) {
    std::fprintf(stderr, "FAIL the Host did not start\n");
    return 1;
  }
  if (!wait_for_host_pipe(name, kWait)) {
    std::fprintf(stderr, "FAIL the Host did not listen\n");
    return 1;
  }
  // After the pipe is listening and before any client connects, require the Host's own
  // announcement. Without it the run cannot claim isolation from the owner's Fcitx data.
  std::ifstream log(out_dir + "\\host.log", std::ios::binary);
  const std::string host_text((std::istreambuf_iterator<char>(log)),
                              std::istreambuf_iterator<char>());
  if (!fusion::host_reports_user_data_disabled(host_text)) {
    host.kill();
    std::fprintf(stderr,
                 "FAIL the Host did not announce that Fcitx user data is DISABLED in %ls\n",
                 host_log.c_str());
    return 1;
  }

  std::vector<std::unique_ptr<Client>> connections;
  for (int i = 0; i < clients; ++i) {
    auto client = std::make_unique<Client>(name, 3000 + static_cast<std::uint64_t>(i), 17u + i);
    if (!client->start()) {
      std::fprintf(stderr, "FAIL client %d did not become ready\n", i);
      return 1;
    }
    connections.push_back(std::move(client));
  }
  std::printf("soak: %d clients connected, %d minutes\n", clients, minutes);

  std::atomic<bool> stop{false};
  // A failed reconnect is a recorded outage, not a reason to lose the whole run. The typist
  // skips dispatch until a controller exists again and counts the failure here.
  std::atomic<unsigned long long> reconnect_failures{0};
  std::atomic<unsigned long long> churn_failures{0};
  std::mutex bindings_mutex;
  std::vector<std::thread> typists;
  for (int i = 0; i < clients; ++i) {
    typists.emplace_back([&, i] {
      // A few keys per second each, with a per-client offset so the connections do not march
      // in lock step.
      const auto period = std::chrono::milliseconds(300 + i * 17);
      std::mt19937 jitter(static_cast<std::uint32_t>(i) + 91u);
      std::size_t keys_since_rotation = 0;
      while (!stop.load()) {
        Client &client = *connections[static_cast<std::size_t>(i)];
        if (!client.healthy()) {
          // A reconnect is part of the product's behaviour, not a failure of the soak. If the
          // Host stays unavailable past the timeout, start() returns false with controller_
          // cleared: typing here would dereference it and end the run. Count the outage and
          // keep this client idle until a later attempt succeeds.
          bool reconnected = false;
          {
            std::lock_guard guard(bindings_mutex);
            client.stop();
            reconnected = client.start();
          }
          if (churn_every != 0)
            ++churn_failures; // a lost link interrupts acknowledgement-based accounting
          if (!reconnected) {
            ++reconnect_failures;
            std::this_thread::sleep_for(period + std::chrono::milliseconds(jitter() % 60));
            continue;
          }
        }
        const double micros = client.type_one_key();
        {
          std::lock_guard<std::mutex> guard(samples_mutex);
          samples.push_back(Sample{micros});
        }
        if (churn_every != 0 && ++keys_since_rotation == churn_every) {
          keys_since_rotation = 0;
          std::lock_guard guard(bindings_mutex);
          if (!client.rotate())
            ++churn_failures;
        }
        std::this_thread::sleep_for(period + std::chrono::milliseconds(jitter() % 60));
      }
    });
  }

  const std::string csv_path = out_dir + "\\soak.csv";
  std::ofstream csv(csv_path, std::ios::binary);
  csv << "minute,private_bytes,handles,threads,keys,keys_this_window,p50_us,p99_us,max_us,"
         "settings_ok,live_contexts,bind_refusals\r\n";
  csv.flush();

  const auto began = std::chrono::steady_clock::now();
  const auto deadline = began + std::chrono::minutes(minutes);
  const auto period = churn_every == 0 ? kSamplePeriod : kChurnSamplePeriod;
  int window = 0;
  bool plateau = true;
  unsigned long long total_keys = 0;
  while (std::chrono::steady_clock::now() < deadline) {
    const auto next = std::min(deadline, began + (window + 1) * period);
    std::this_thread::sleep_until(next);
    ++window;
    const HostProcess::Metrics metrics = host.sample();
    std::vector<Sample> window_samples;
    {
      std::lock_guard<std::mutex> guard(samples_mutex);
      window_samples.swap(samples);
    }
    std::vector<double> micros;
    micros.reserve(window_samples.size());
    for (const Sample &sample : window_samples)
      micros.push_back(sample.micros);
    const bool settings = settings_read(name);
    total_keys += micros.size();
    // Sample between rotations. Every counted bind was acknowledged and every
    // preceding drop completed on the same link. A lost link fails churn mode.
    std::ptrdiff_t live_contexts = 0;
    {
      std::lock_guard guard(bindings_mutex);
      live_contexts = std::count_if(connections.begin(), connections.end(),
                                    [](const auto &client) { return client->live(); });
    }
    plateau = plateau && live_contexts == clients && metrics.valid;
    const auto sampled_minute = std::chrono::duration_cast<std::chrono::minutes>(next - began);
    csv << sampled_minute.count() << ',' << metrics.private_bytes << ',' << metrics.handles << ','
        << metrics.threads << ',' << total_keys << ',' << micros.size() << ','
        << percentile(micros, 0.50) << ',' << percentile(micros, 0.99) << ','
        << percentile(micros, 1.0) << ',' << (settings ? 1 : 0) << ',' << live_contexts << ','
        << bind_refusals.load() << "\r\n";
    csv.flush();
    std::printf("window %d: keys=%zu p50=%.0fus p99=%.0fus max=%.0fus private=%llu handles=%lu "
                "threads=%lu settings=%d\n",
                window, micros.size(), percentile(micros, 0.50), percentile(micros, 0.99),
                percentile(micros, 1.0), metrics.private_bytes, metrics.handles, metrics.threads,
                settings ? 1 : 0);
    std::fflush(stdout);
  }

  stop.store(true);
  for (auto &thread : typists)
    thread.join();
  for (auto &client : connections)
    if (!client->stop() && churn_every != 0)
      ++churn_failures;
  csv.close();
  host.kill();
  std::printf("soak done: %d windows, reconnect failures=%llu, CSV %s\n", window,
              reconnect_failures.load(), csv_path.c_str());
  if (churn_every == 0)
    return 0;
  const auto fewest = std::min_element(connections.begin(), connections.end(),
                                       [](const auto &a, const auto &b) {
                                         return a->contexts_started() < b->contexts_started();
                                       });
  const bool passed = plateau && bind_refusals.load() == 0 && churn_failures.load() == 0;
  std::printf("churn %s: fewest contexts per client=%zu plateau=%d bind refusals=%llu "
              "lifecycle failures=%llu\n", passed ? "PASS" : "FAIL", (*fewest)->contexts_started(),
              plateau ? 1 : 0, bind_refusals.load(), churn_failures.load());
  return passed ? 0 : 1;
}
