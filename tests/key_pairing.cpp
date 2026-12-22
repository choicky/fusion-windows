// R53 measurement: the T/K pairing counters are content-free, and these are the checks that say
// so — the counts themselves, and the one property that makes them safe to write: a summary line
// carries no key identity at all.

#include "tsf/key_pairing.hpp"
#include "tsf/diag_summary.hpp"
#include "tsf/key_sample.hpp"

#include <cstdio>
#include <stdexcept>
#include <string>

using fusion::tsf::KeyEventId;
using fusion::tsf::KeyPairing;

namespace {

void require(bool ok, const char *message) {
  if (!ok)
    throw std::runtime_error(message);
}

KeyEventId id(std::uint32_t scan, std::uint32_t time) { return KeyEventId{scan, time}; }

void measurement_cases() {
  using namespace fusion::tsf;
  KeyPairing p;
  KeyWindow w;
  require(p.on_test_key(id(30, 1000), true) == 1 &&
              p.on_key_down(id(30, 1016), &w.outcomes) == 1 && p.paired_true() &&
              w.outcomes.t_k_time_shifted == 1 && !p.counters().t_true_without_k &&
              !p.counters().k_without_t, "message drift split a pair");
  p.reset();
  for (unsigned i = 1; i <= 2; ++i)
    require(p.on_test_key(id(0, 0), true) == i && p.on_key_down(id(0, 0)) == i,
            "closed zero-time press reused");
  require(!p.counters().t_repeated && !p.counters().k_without_t, "zero time totals");
  p.reset();
  require(p.on_test_key(id(30, 0), true) == 1 &&
              p.on_test_key_up({30, 0, false, false, true}) == 2 &&
              p.counters().t_true_without_k == 1, "same tick release");
  require(p.on_test_key(id(30, 0), true) == 3 &&
              p.on_test_key({30, 0, false, true}, true) == 4 &&
              p.on_test_key({30, 0, true, true}, true) == 5 &&
              p.on_test_key({30, 1, true, true}, false) == 5 &&
              p.on_key_down({30, 1, true, true}) == 5 && p.paired_true(),
          "repeat, extension or earlier TRUE");
  using fusion::measurement::LatencyHistogram;
  for (std::size_t i = 0; i < LatencyHistogram::edges.size(); ++i) {
    LatencyHistogram h;
    const auto edge = h.edges[i];
    h.add(edge - 1);
    h.add(edge);
    require(h.buckets[i] == 1 && h.buckets[i + 1] == 1 && h.n == 2 &&
                h.sum_us == 2 * edge - 1 && h.max_us == edge, "bucket boundary");
  }
  KeySample sample{[]() noexcept -> KeySample::Tick { return 13; }};
  sample.finish_send(1, true);
  require(sample.link_failed && !sample.sent && !sample.rpc, "unwritten request counted as RPC");
  sample.link_failed = false;
  sample.finish_send(8, false);
  require(sample.sent && sample.rpc == 5, "missing RPC sample");
  ++w.outcomes.bind_refused;
  w.complete(true, true, false, 1, 2, 0);
  require(w.outcomes.k_link_fail == 1 && !w.outcomes.k_local_only && !w.rpc.n,
          "link failure counted as local or RPC");
  w.complete(false, false, false, 1, 0, 0);
  w.complete(false, false, true, 20, 2, 5);
  require(w.outcomes.line(w.window_seq) ==
              "window_seq=1 t_true_k_fail_open=1 bind_refused=1 k_link_fail=1 k_rpc=1 "
              "k_local_only=1 t_k_time_shifted=1" && w.rpc.n == 1 && w.local.sum_us == 14,
          "outcome contract");
  for (const auto &line : {w.outcomes.line(1), w.total.line("k_total", 1, 2, 3)})
    require(line.find("vk") == line.npos && line.find("scan") == line.npos &&
                line.find("0x") == line.npos, "identity in summary");
  w.advance();
  require(w.window_seq == 2 && !w.total.n && !w.outcomes.k_rpc && p.counters().k == 1,
          "window reset affected cumulative counters");
  require(diag::image_name(L"C:\\User Name/app= +.-中.exe") == "app__+.-_.exe" &&
              diag::image_name(L"") == "unknown" && diag::image_name(L"dir/") == "unknown" &&
              diag::image_name(std::wstring(90, L'a')) == std::string(64, 'a'), "image policy");
}

void check_pairing() {
  KeyPairing pairing;
  // One key, T then K: one of each, nothing unpaired.
  require(pairing.on_test_key(id(0x1E, 100), true) == 1, "the first key did not start at 1");
  require(pairing.on_key_down(id(0x1E, 100)) == 1, "K did not reuse the key's sequence number");
  require(pairing.counters().t == 1 && pairing.counters().t_true == 1 &&
              pairing.counters().k == 1,
          "a paired key was not counted once");
  require(pairing.counters().t_true_without_k == 0, "a completed pair was counted as unpaired");

  // The next key is a new sequence number.
  require(pairing.on_test_key(id(0x30, 200), false) == 2, "a new key did not advance the number");
  require(pairing.on_key_down(id(0x30, 200)) == 2, "K of the second key lost its number");
  require(pairing.counters().t_true == 1, "a FALSE T was counted as TRUE");

  // T TRUE and no K before the next key: the claim the host did not follow through.
  (void)pairing.on_test_key(id(0x1F, 300), true);
  (void)pairing.on_test_key(id(0x20, 400), true);
  require(pairing.counters().t_true_without_k == 1,
          "a T that answered TRUE with no K was not counted");
  (void)pairing.on_key_down(id(0x20, 400));
  require(pairing.counters().t_true_without_k == 1, "a completed pair changed the unpaired count");

  // The same physical key asked twice: same scan code and message time.
  const std::uint64_t first = pairing.on_test_key(id(0x21, 500), true);
  const std::uint64_t second = pairing.on_test_key(id(0x21, 500), true);
  require(first == second, "a repeated T was given a new sequence number");
  require(pairing.counters().t_repeated == 1, "a repeated T was not counted");
  (void)pairing.on_key_down(id(0x21, 500));

  // K without T.
  (void)pairing.on_key_down(id(0x22, 600));
  require(pairing.counters().k_without_t == 1, "a K with no T was not counted");

  // The intervening K closed the earlier press of this scan code.
  (void)pairing.on_test_key(id(0x21, 700), true);
  require(pairing.counters().t_repeated == 1, "a second press was counted as a repeated T");

  // A release is numbered but is not a press.
  const auto before = pairing.counters();
  const std::uint64_t release = pairing.on_test_key_up(KeyEventId{0x21, 800, false, true, true});
  require(release > 0, "a release was not numbered");
  require(pairing.counters().t == before.t && pairing.counters().k == before.k,
          "a release was counted as a press");

  // flush() closes an open TRUE pair, which is what deactivate needs.
  (void)pairing.on_test_key(id(0x23, 900), true);
  const std::uint64_t unpaired = pairing.counters().t_true_without_k;
  pairing.flush();
  require(pairing.counters().t_true_without_k == unpaired + 1,
          "flush did not close the open pair");
  pairing.flush();
  require(pairing.counters().t_true_without_k == unpaired + 1, "flush counted the same pair twice");

  // async_effects counts every applied write, not every pump session.
  pairing.on_async_effects(3);
  pairing.on_async_effects(2);
  require(pairing.counters().async_effects == 5, "async writes were not counted individually");
  pairing.on_async_effects(0);
  require(pairing.counters().async_effects == 5, "an empty pump changed the write count");
}

void check_repeated_answers() {
  // A re-entrant T for the same physical key is still a T and must be counted with the answer
  // it actually gave, even when that answer changes between the two calls.
  KeyPairing reentrant;
  const std::uint64_t first = reentrant.on_test_key(id(0x35, 1000), false);
  const std::uint64_t second = reentrant.on_test_key(id(0x35, 1000), true);
  require(first == second, "a re-entrant T changed the physical key's number");
  require(reentrant.counters().t == 2 && reentrant.counters().t_true == 1 &&
              reentrant.counters().t_repeated == 1,
          "a re-entrant T was not counted with its own answer");
  require(reentrant.latest_answer(), "the latest T answer was not recorded separately");

  // TRUE then FALSE for the same key with no K: the earlier unmatched TRUE survives the
  // repeated FALSE, so the next key closes it exactly once.
  KeyPairing unmatched;
  (void)unmatched.on_test_key(id(0x36, 1100), true);
  (void)unmatched.on_test_key(id(0x36, 1100), false);
  require(unmatched.counters().t == 2 && unmatched.counters().t_true == 1,
          "a repeated FALSE changed the T counts");
  require(!unmatched.latest_answer(), "the latest answer was not updated by a FALSE T");
  (void)unmatched.on_test_key(id(0x37, 1200), true);
  require(unmatched.counters().t_true_without_k == 1,
          "a repeated FALSE erased an unmatched TRUE");

  // The same pair followed by K completes it: nothing is unmatched.
  KeyPairing completed;
  (void)completed.on_test_key(id(0x38, 1300), true);
  (void)completed.on_test_key(id(0x38, 1300), false);
  (void)completed.on_key_down(id(0x38, 1300));
  require(completed.counters().t_true_without_k == 0 && completed.counters().k == 1,
          "a K after a repeated FALSE did not complete the earlier TRUE");
}

void check_summary_shape() {
  KeyPairing pairing;
  for (std::uint32_t i = 0; i < 200; ++i) {
    const KeyEventId key = id(0x10 + (i % 20), 1000 + i);
    (void)pairing.on_test_key(key, i % 3 == 0);
    (void)pairing.on_key_down(key);
    if (i + 1 < 200)
      require(!pairing.summary_due(), "the summary was due before 200 keys");
  }
  require(pairing.summary_due(), "the summary was not due at 200 keys");
  const std::string line = pairing.summary();
  // Exactly the documented fields, in order, and nothing else: a summary line that carried a
  // key, a context or a character would defeat the point of counting instead of logging keys.
  require(line.rfind("t=200 t_true=67 k=200 ", 0) == 0, "the summary fields are not the contract");
  require(line.find("t_true_without_k=") != std::string::npos &&
              line.find("t_repeated=") != std::string::npos &&
              line.find("k_without_t=") != std::string::npos &&
              line.find("async_effects=") != std::string::npos,
          "a summary field is missing");
  require(line.find("vk") == std::string::npos && line.find("scan") == std::string::npos &&
              line.find("0x") == std::string::npos,
          "the summary carries a key identity");
  std::printf("summary: %s\n", line.c_str());
}

} // namespace

int main() {
  try {
    measurement_cases();
    check_pairing();
    check_repeated_answers();
    check_summary_shape();
    std::printf("PASS key pairing counters\n");
    return 0;
  } catch (const std::exception &error) {
    std::fprintf(stderr, "FAIL %s\n", error.what());
    return 1;
  }
}
