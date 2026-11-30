#pragma once
#include "fusion/core.hpp"
#include <cstdint>
namespace fusion::tsf {
inline bool async_admitted(std::int32_t outer, std::int32_t inner) {
  return outer >= 0 && inner == 0x00040300; // SDK TF_S_ASYNC: admission only
}

// The one write-outcome rule (R55). Inputs: whether the TSF write call itself
// succeeded, and whether a composition-end step failed after that successful
// write. Output: RefusedNoMutation for a failed write (a known no-mutation, so
// the queued work may be retried), AppliedReadback for a successful write, and
// Indeterminate only for the failed composition end, where the composition may
// still be open. A later readback mismatch, a missing inserted range or a failed
// caret move is NOT an input: the application may have changed its own text, and
// the caller reports that as a content-free diagnostic. Never throws.
inline EditResult observed_edit(bool write_succeeded, bool composition_end_failed) {
  if (!write_succeeded)
    return EditResult::RefusedNoMutation;
  return composition_end_failed ? EditResult::Indeterminate : EditResult::AppliedReadback;
}
inline bool same_entry_generation(std::uint64_t captured, std::uint64_t live) {
  return captured == live;
}
} // namespace fusion::tsf
