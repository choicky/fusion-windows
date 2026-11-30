#pragma once
#include "fusion/core.hpp"
#include <cstdint>
namespace fusion::tsf {
inline bool async_admitted(std::int32_t outer, std::int32_t inner) {
  return outer >= 0 && inner == 0x00040300; // SDK TF_S_ASYNC: admission only
}

// Takes the TSF write call's success and returns AppliedReadback on success
// or RefusedNoMutation on failure. Readback, caret and composition cleanup
// are handled by the caller. Never throws.
inline EditResult observed_edit(bool write_succeeded) {
  return write_succeeded ? EditResult::AppliedReadback : EditResult::RefusedNoMutation;
}
inline bool same_entry_generation(std::uint64_t captured, std::uint64_t live) {
  return captured == live;
}
} // namespace fusion::tsf
