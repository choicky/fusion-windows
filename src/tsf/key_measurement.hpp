#pragma once

#include "tsf/diag.hpp"
#include "tsf/key_pairing.hpp"
#include "tsf/key_sample.hpp"
#include <windows.h>

namespace fusion::tsf::measurement_detail {
inline std::uint64_t tick() noexcept {
  LARGE_INTEGER value{};
  QueryPerformanceCounter(&value);
  return value.QuadPart;
}

inline std::uint64_t micros(std::uint64_t ticks) noexcept {
  static const auto frequency = [] {
    LARGE_INTEGER value{};
    QueryPerformanceFrequency(&value);
    return static_cast<std::uint64_t>(value.QuadPart);
  }();
  return ticks * 1000000 / frequency;
}

// Only accessed behind the opt-in. Keep cumulative pairing separate from
// windowed timings. Defer emission until nested callbacks have returned.
struct ThreadData {
  KeyPairing pairing;
  KeyWindow window;
  std::uint64_t start = GetTickCount64();
  unsigned depth{};
  bool due{}, deactivate{};

  void flush() noexcept {
    if (depth || (!due && !deactivate))
      return;
    const auto end = GetTickCount64();
    try {
      diag::summary("KEY_PAIRING", pairing.summary().c_str());
      diag::summary("KEY_OUTCOMES", window.outcomes.line(window.window_seq).c_str());
      auto emit = [&](const char *name, const measurement::LatencyHistogram &hist) {
        if (hist.n)
          diag::summary("KEY_LATENCY", hist.line(name, window.window_seq, start, end).c_str());
      };
      emit("t", window.t);
      emit("k_total", window.total);
      emit("k_link", window.link);
      emit("k_rpc", window.rpc);
      emit("k_local", window.local);
      if (deactivate)
        diag::summary("DEACTIVATE", "");
    } catch (...) {
      // A dropped window is visible as a sequence gap.
    }
    window.advance();
    start = end;
    due = deactivate = false;
  }
};

inline ThreadData &data() {
  thread_local ThreadData state;
  return state;
}

inline KeyEventId identity(LPARAM param) {
  const auto raw = static_cast<std::uint32_t>(param);
  return {(raw >> 16) & 0xff, static_cast<std::uint32_t>(GetMessageTime()), (raw & (1u << 24)) != 0,
          (raw & (1u << 30)) != 0, (raw & (1u << 31)) != 0};
}

// Lifetime covers all early returns. A nested K gets its own sample and
// restores the enclosing span. The clock stops before summary formatting.
class Callback {
public:
  explicit Callback(BOOL *answer = nullptr)
      : start_(tick()), state_(data()), previous_(KeySample::current), answer_(answer) {
    ++state_.depth;
    KeySample::current = answer ? &sample_ : nullptr;
  }

  std::uint64_t arrival(LPARAM param) {
    const auto seq = state_.pairing.on_key_down(identity(param), &state_.window.outcomes);
    claimed_ = state_.pairing.paired_true();
    state_.due |= state_.pairing.summary_due();
    return seq;
  }

  ~Callback() {
    const auto elapsed = micros(tick() - start_);
    KeySample::current = previous_;
    if (answer_) {
      state_.window.complete(claimed_ && sample_.fail_open && !*answer_, sample_.link_failed,
                             sample_.sent, elapsed, micros(sample_.link), micros(sample_.rpc));
    } else {
      state_.window.t.add(elapsed);
    }
    --state_.depth;
    state_.flush();
  }

private:
  std::uint64_t start_;
  ThreadData &state_;
  KeySample *previous_;
  BOOL *answer_;
  KeySample sample_{tick};
  bool claimed_{};
};
} // namespace fusion::tsf::measurement_detail
