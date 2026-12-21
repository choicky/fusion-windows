#pragma once

// R53 measurement: content-free T/K pairing counters.
//
// TSF asks the text service twice per key — OnTestKeyDown (T) and OnKeyDown (K) — and some
// hosts ask T more than once, or never deliver K, or deliver K without T. Whether a host does
// that decides which design Fusion can use (see the key-decision survey): the Weasel model
// processes in T and caches for K, and it only works if T and K really do pair.
//
// Only hardware flags and arrival order determine identity. Message time
// measures drift between callbacks. Neither identity nor time is logged.
//
// Everything here is a pure state machine so it can be unit-tested without TSF.

#include "latency.hpp"

#include <cstdint>
#include <string>

namespace fusion::tsf {

// Message time is deliberately excluded from equality (I2).
struct KeyEventId {
  std::uint32_t scan = 0;
  std::uint32_t time = 0;
  bool extended{}, prev_down{}, transition_up{};
  bool operator==(const KeyEventId &other) const {
    return scan == other.scan && extended == other.extended && prev_down == other.prev_down &&
           transition_up == other.transition_up;
  }
  bool operator!=(const KeyEventId &other) const { return !(*this == other); }
};

struct KeyPairingCounters {
  std::uint64_t t = 0;                // T calls
  std::uint64_t t_true = 0;           // ... that answered TRUE
  std::uint64_t k = 0;                // K calls
  std::uint64_t t_true_without_k = 0; // T answered TRUE and no K followed before the next key
  std::uint64_t t_repeated = 0;       // a second T for the same physical key
  std::uint64_t k_without_t = 0;      // K arrived with no T for that key
  std::uint64_t async_effects = 0;    // document writes that ran in an async edit session
};

struct KeyOutcomes {
  std::uint64_t t_true_k_fail_open{}, bind_refused{}, k_link_fail{}, k_rpc{},
      k_local_only{}, t_k_time_shifted{};
  std::string line(std::uint64_t seq) const;
};

struct KeyWindow {
  KeyOutcomes outcomes;
  measurement::LatencyHistogram t, total, link, rpc, local;
  std::uint64_t window_seq = 1;
  void complete(bool lost, bool failed_link, bool sent, std::uint64_t elapsed,
                std::uint64_t link_us, std::uint64_t rpc_us) noexcept;
  void advance() noexcept {
    const auto next = window_seq + 1;
    *this = {};
    window_seq = next;
  }
};

class KeyPairing {
public:
  // Every entry point returns the sequence number of the physical key the event belongs to, so
  // the log can pair the lines without carrying the key. T and K for one key share it; a new
  // key starts the next one.
  std::uint64_t on_test_key(KeyEventId id, bool eligible);
  std::uint64_t on_key_down(KeyEventId id, KeyOutcomes *outcomes = nullptr);
  bool paired_true() const { return paired_true_; }
  // Releases are numbered from the same counter so the log stays ordered, but they are not part
  // of the press counters: a release is a different physical event with transition_up set.
  std::uint64_t on_test_key_up(KeyEventId id);
  std::uint64_t on_key_up(KeyEventId id);
  // Input: the number of document writes just applied; output: none; never throws.
  void on_async_effects(std::uint64_t count);

  // A T that answered TRUE and was never followed by K is only knowable when the next key
  // arrives — or when the context goes away. `flush` closes the open pair without inventing a
  // key, so a deactivate does not lose the last one.
  void flush();

  // True once every 200 K events, which is where the caller writes the summary line.
  bool summary_due() const;
  // `t=.. t_true=.. k=.. t_true_without_k=.. t_repeated=.. k_without_t=.. async_effects=..`
  std::string summary() const;
  const KeyPairingCounters &counters() const { return counters_; }
  // The answer of the most recent T, held separately from whether an earlier TRUE is still
  // unmatched: a repeated FALSE must not erase that earlier claim.
  bool latest_answer() const { return latest_answer_; }
  void reset();

private:
  std::uint64_t touch(KeyEventId id);
  KeyPairingCounters counters_{};
  KeyEventId current_{};
  std::uint64_t sequence_ = 0;
  bool paired_true_ = false;
  bool closed_by_k_ = false;
  bool started_ = false;
  bool seen_t_ = false;      // a T was seen for the current key
  bool unmatched_true_ = false; // an earlier TRUE for this key has not seen a K yet
  bool latest_answer_ = false;  // the answer of the most recent T for this key
};

} // namespace fusion::tsf
