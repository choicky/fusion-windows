#pragma once

#include "fusion/backend.hpp"
#include "tsf/key_pairing.hpp"
#include "tsf/key_sample.hpp"

namespace fusion::test {
// Exercise the production counters with a real pipe result and deterministic ticks.
inline bool measured_send_matches(const BackendBatch &batch, bool expect_rpc) {
  tsf::KeySample sample{[]() noexcept -> tsf::KeySample::Tick { return 17; }};
  sample.finish_send(10, batch.transport_generated);
  tsf::KeyWindow window;
  window.complete(false, sample.link_failed, sample.sent, 11, 2, sample.rpc);
  const auto &counts = window.outcomes;
  return counts.k_rpc == (expect_rpc ? 1u : 0u) &&
         counts.k_link_fail == (expect_rpc ? 0u : 1u) && counts.k_local_only == 0 &&
         window.rpc.n == counts.k_rpc && window.rpc.sum_us == (expect_rpc ? 7u : 0u);
}
} // namespace fusion::test
