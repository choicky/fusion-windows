#pragma once
#include <string_view>
#include <windows.h>

namespace fusion::tsf {
// One instance per candidate view, used and released on the window thread.
// The selected GDI font defines the line box. No font engine is loaded to measure.
// paint returns false for plain strings (caller retains its exact GDI path).
// For mixed strings it draws the entire line, falling back to GDI for unsupported clusters
// and suppressing further attempts only after a renderer failure.
class CandidateEmoji {
public:
  CandidateEmoji() = default;
  ~CandidateEmoji();
  CandidateEmoji(const CandidateEmoji &) = delete;
  CandidateEmoji &operator=(const CandidateEmoji &) = delete;
  void reset();
  static int width(HDC dc, std::wstring_view text);
  bool paint(HDC dc, std::wstring_view text, int x, int top, int right, COLORREF colour,
             bool contrast, bool detail = false);
#ifdef FUSION_EMOJI_TEST
  static inline thread_local size_t live_interfaces = 0, rasterizations = 0;
  int fail_stage = 0, attempts = 0;
#endif
private:
  struct Renderer;
  Renderer *renderer_ = nullptr;
  bool failed_ = false;
};
} // namespace fusion::tsf
