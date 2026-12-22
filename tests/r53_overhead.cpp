// One mode per process because opt-in is immutable. Run in a scratch directory.
// Mock T/K exercises diagnostics only, without TSF, IPC or document operations.
#include "tsf/key_measurement.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <optional>

using namespace fusion::tsf;
namespace m = fusion::tsf::measurement_detail;

namespace {
void mock_key(bool histogram_only) {
  BOOL answer = FALSE;
  {
    std::optional<m::Callback> test;
    if (diag::enabled())
      test.emplace();
    const auto seq = test ? m::data().pairing.on_test_key(m::identity(0), true) : 0;
    if (!histogram_only)
      diag::diagf("TEST_KEY", "seq=%llu eligible=1 sent=0 result=none", seq);
  }
  std::optional<m::Callback> key;
  if (diag::enabled())
    key.emplace(&answer);
  const auto seq = key ? key->arrival(0) : 0;
  if (!histogram_only) {
    diag::diagf("KEY_ARRIVAL", "seq=%llu ctx=%p cid=7", seq, static_cast<void *>(nullptr));
    diag::diagf("CLASSIFY", "type=%d policy=1 ctrl=0 alt=0 win=0", 0);
    diag::diagf("BACKEND", "symbolic=%s intent=0 route=Pass eaten=0", "mock");
  }
  if (key) {
    auto &sample = *KeySample::current;
    const auto start = m::tick();
    const auto sent = m::tick();
    sample.link = sent - start;
    sample.rpc = m::tick() - sent;
    sample.sent = true;
    if (histogram_only)
      m::data().due = false; // retain all samples in memory, no flush
  }
}
} // namespace

int main(int argc, char **argv) {
  if (argc != 2)
    return 2;
  const std::string mode(argv[1]);
  if (mode != "off" && mode != "histogram" && mode != "full")
    return 2;
  const bool hist = mode == "histogram";
  const auto file = "bench-" + std::to_string(GetCurrentProcessId()) + ".log";
  const auto summary = "fusion-summary-" + file;
  if (std::filesystem::exists(file) || std::filesystem::exists(summary) ||
      !SetEnvironmentVariableA("FUSION_TSF_LOG", file.c_str()) ||
      !SetEnvironmentVariableA("FUSION_TSF_DIAGNOSTICS", mode == "off" ? "0" : "1") ||
      diag::enabled() != (mode != "off"))
    return 2;
  using Clock = std::chrono::steady_clock;
  const auto start = Clock::now();
  constexpr unsigned count = 10000;
  for (unsigned i = 0; i < count; ++i)
    mock_key(hist);
  const auto ns = std::chrono::duration<double, std::nano>(Clock::now() - start).count();
  if (std::filesystem::exists(file) != (mode == "full") ||
      std::filesystem::exists(summary) != (mode == "full") ||
      (hist && m::data().window.total.n != count) ||
      (mode == "full" &&
       m::data().window.window_seq != 1 + count / fusion::measurement::window_size))
    return 1;
  std::printf("%s %u keys %.2f ns/key\n", argv[1], count, ns / count);
}
