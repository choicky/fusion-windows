#pragma once

// Bounded development diagnostics for the Stage 2.5 real-TSF shell. The log is
// observability only: it never changes product semantics, never gates behavior,
// and bounds each stream independently (2 MiB). Logging failures are silently ignored.

#include "latency.hpp"
#include <cstddef>

namespace fusion::tsf::diag {

// Process opt-in, cached on first use. Missing or invalid settings disable logging.
bool enabled() noexcept;

// Append one structured line: event name plus pre-formatted details.
// Thread-safe. First use opens the log file lazily; the path is taken from the
// FUSION_TSF_LOG environment variable (exact file path) and otherwise defaults
// to %LOCALAPPDATA%\fusion-tsf\fusion-tsf-<pid>.log.
// Opt-in fusion-summary-tsf-<pid>.log (override: sibling fusion-summary-<basename>
// with .log added if missing) starts with PROCESS exe=<sanitized basename> arch=<x86|x64>.
// Collisions use the first free numeric suffix starting at -2 before .log.
// Only detail recreates. No TIP pruning. Delete both after measurement.
void event(const char *name, const char *details);
// Technical summary only. Silently stops at the first line exceeding the cap.
void summary(const char *name, const char *details);

// Convenience wrappers used by the TSF shell.
void info(const char *name, const char *details);
void warn(const char *name, const char *details);

// Test/driver support: upper bound honored for the auto-truncate behavior.
inline constexpr std::size_t kMaxFileBytes = measurement::file_limit;

// Logs one event from its name and printf-style details, truncating at the buffer size and ignoring failures as in event().
void diagf(const char *name, const char *fmt, ...);

} // namespace fusion::tsf::diag
