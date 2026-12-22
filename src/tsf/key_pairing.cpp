#include "tsf/key_pairing.hpp"

#include <cstdio>

namespace fusion::tsf {

std::uint64_t KeyPairing::touch(KeyEventId id) {
  if (!started_ || closed_by_k_ || id != current_) {
    closed_by_k_ = false;
    // The previous key is finished: a T that answered TRUE and never saw K was a claim the
    // host did not follow through, which is the one shape the Weasel model cannot tolerate.
    if (unmatched_true_)
      ++counters_.t_true_without_k;
    unmatched_true_ = false;
    latest_answer_ = false;
    seen_t_ = false;
    current_ = id;
    ++sequence_;
    started_ = true;
  }
  return sequence_;
}

std::uint64_t KeyPairing::on_test_key(KeyEventId id, bool eligible) {
  const std::uint64_t sequence = touch(id);
  ++counters_.t;
  if (seen_t_)
    ++counters_.t_repeated; // the same physical key asked twice
  current_.time = id.time; // compare K with the most recent T
  seen_t_ = true;
  // Record the latest answer, but do not erase an earlier unmatched TRUE: a host that tests
  // the same key TRUE and then FALSE still made the claim, and if no K follows it is exactly
  // the unmatched TRUE this counter exists to count.
  latest_answer_ = eligible;
  if (eligible) {
    ++counters_.t_true;
    unmatched_true_ = true;
  }
  return sequence;
}

std::uint64_t KeyPairing::on_key_down(KeyEventId id, KeyOutcomes *outcomes) {
  const std::uint64_t sequence = touch(id);
  ++counters_.k;
  paired_true_ = unmatched_true_;
  closed_by_k_ = true;
  if (outcomes && seen_t_ && current_.time != id.time)
    ++outcomes->t_k_time_shifted;
  if (unmatched_true_) {
    unmatched_true_ = false; // the earlier TRUE for this key is now paired
  } else if (!seen_t_) {
    ++counters_.k_without_t;
  }
  return sequence;
}

std::uint64_t KeyPairing::on_test_key_up(KeyEventId id) { return touch(id); }

std::uint64_t KeyPairing::on_key_up(KeyEventId id) { return touch(id); }

void KeyPairing::on_async_effects(std::uint64_t count) { counters_.async_effects += count; }

void KeyPairing::flush() {
  if (unmatched_true_) {
    ++counters_.t_true_without_k;
    unmatched_true_ = false;
  }
  latest_answer_ = false;
  seen_t_ = false;
  started_ = closed_by_k_ = paired_true_ = false;
}

bool KeyPairing::summary_due() const {
  return counters_.k != 0 && counters_.k % measurement::window_size == 0;
}

std::string KeyPairing::summary() const {
  char line[320];
  const int length = std::snprintf(line, sizeof(line),
                                   "t=%llu t_true=%llu k=%llu t_true_without_k=%llu "
                                   "t_repeated=%llu k_without_t=%llu async_effects=%llu",
                                   static_cast<unsigned long long>(counters_.t),
                                   static_cast<unsigned long long>(counters_.t_true),
                                   static_cast<unsigned long long>(counters_.k),
                                   static_cast<unsigned long long>(counters_.t_true_without_k),
                                   static_cast<unsigned long long>(counters_.t_repeated),
                                   static_cast<unsigned long long>(counters_.k_without_t),
                                   static_cast<unsigned long long>(counters_.async_effects));
  return length > 0 ? std::string(line, static_cast<std::size_t>(length)) : std::string();
}

void KeyPairing::reset() {
  counters_ = KeyPairingCounters{};
  current_ = KeyEventId{};
  sequence_ = 0;
  started_ = closed_by_k_ = paired_true_ = false;
  seen_t_ = false;
  unmatched_true_ = false;
  latest_answer_ = false;
}

std::string KeyOutcomes::line(std::uint64_t seq) const {
  return "window_seq=" + std::to_string(seq) +
         " t_true_k_fail_open=" + std::to_string(t_true_k_fail_open) +
         " bind_refused=" + std::to_string(bind_refused) +
         " k_link_fail=" + std::to_string(k_link_fail) +
         " k_rpc=" + std::to_string(k_rpc) +
         " k_local_only=" + std::to_string(k_local_only) +
         " t_k_time_shifted=" + std::to_string(t_k_time_shifted);
}

void KeyWindow::complete(bool lost, bool failed_link, bool sent, std::uint64_t elapsed,
                         std::uint64_t link_us, std::uint64_t rpc_us) noexcept {
  outcomes.t_true_k_fail_open += lost;
  if (sent)
    ++outcomes.k_rpc;
  else if (failed_link)
    ++outcomes.k_link_fail;
  else
    ++outcomes.k_local_only;
  total.add(elapsed);
  link.add(link_us);
  if (sent)
    rpc.add(rpc_us);
  local.add(elapsed > link_us + rpc_us ? elapsed - link_us - rpc_us : 0);
}

} // namespace fusion::tsf
