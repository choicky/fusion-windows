#pragma once

// Shared, allocation-free sampling. Callers supply monotonic microseconds and
// serialize access (thread-local in the TIP, under the Host diagnostics lock).
#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <string>

namespace fusion::measurement {
inline constexpr unsigned window_size = 200;
inline constexpr std::size_t file_limit = 2u * 1024u * 1024u;

struct LatencyHistogram {
  static constexpr std::array<unsigned, 35> edges{
      100,   200,   300,   400,    500,    600,    700,    800,    900,     1000,    2000,   3000,
      4000,  5000,  6000,  7000,   8000,   9000,   10000,  20000,  30000,   40000,   50000,  60000,
      70000, 80000, 90000, 100000, 150000, 200000, 300000, 500000, 1000000, 1500000, 2000000};
  std::array<std::uint64_t, edges.size() + 1> buckets{};
  std::uint64_t max_us{}, sum_us{}, n{};

  void add(std::uint64_t us) noexcept {
    ++buckets[std::upper_bound(edges.begin(), edges.end(), us) - edges.begin()];
    ++n;
    sum_us += us;
    max_us = (std::max)(max_us, us);
  }

  std::string line(const char *series, std::uint64_t seq, std::uint64_t start,
                   std::uint64_t end) const {
    char header[256];
    std::snprintf(header, sizeof(header),
                  "series=%s window_seq=%" PRIu64 " window_start_ts=%" PRIu64
                  " window_end_ts=%" PRIu64 " "
                  "n=%" PRIu64 " max_us=%" PRIu64 " sum_us=%" PRIu64 " b=",
                  series, seq, start, end, n, max_us, sum_us);
    std::string result(header);
    for (std::size_t i = 0; i < buckets.size(); ++i) {
      if (i)
        result += ',';
      result += std::to_string(buckets[i]);
    }
    return result;
  }
};
} // namespace fusion::measurement
