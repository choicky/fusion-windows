#pragma once

#include "fusion/backend.hpp"

#include <windows.h>

#include <cstdio>
#include <string>

#define CHECK(cond)                                                                                \
  do {                                                                                             \
    if (!(cond)) {                                                                                 \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                         \
      ++failures;                                                                                  \
    }                                                                                              \
  } while (0)

namespace candidate_window_layout::detail {

// Short CJK candidates with a label and a comment: the shape the Pinyin engine produces.
inline fusion::CandidatePage make_page(fusion::CandidateLayout layout, int entries) {
  fusion::CandidatePage page;
  page.layout = layout;
  page.cursor_index = 0;
  for (int index = 0; index < entries; ++index) {
    fusion::CandidateEntry entry;
    entry.label = std::to_string(index + 1) + ". ";
    entry.text = "候选" + std::to_string(index + 1);
    entry.comment = "c" + std::to_string(index);
    page.entries.push_back(std::move(entry));
  }
  return page;
}

inline RECT window_rect(HWND hwnd) {
  RECT rect{};
  if (hwnd != nullptr)
    GetWindowRect(hwnd, &rect);
  return rect;
}

// Configure this process to write fence diagnostics into its scratch directory.
void configure_fence_log();

// Exercise ownership and repositioning with the given page size.
// Failed checks are reported on stderr and increment failures.
void run_ownership_checks(int entries, int &failures);

} // namespace candidate_window_layout::detail
