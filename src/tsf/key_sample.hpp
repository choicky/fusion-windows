#pragma once

#include <cstdint>

namespace fusion::tsf {
// Non-owning observer installed only for an opted-in synchronous K callback.
// The semantic layer neither reads settings nor depends on a platform clock.
struct KeySample {
  using Tick = std::uint64_t;
  Tick (*clock)() noexcept;
  Tick link{}, rpc{};
  bool sent{}, link_failed{}, fail_open{};
  // A transport-generated Forward proves no request bytes were written.
  // Count that key as a link failure. Uncertain writes and post-write
  // timeouts still contribute to the RPC series.
  void finish_send(Tick start, bool transport_generated) noexcept {
    if (transport_generated) {
      link_failed = true;
    } else {
      rpc += clock() - start;
      sent = true;
    }
  }

  inline static thread_local KeySample *current = nullptr;
};
} // namespace fusion::tsf
