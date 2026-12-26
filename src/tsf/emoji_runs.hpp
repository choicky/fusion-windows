#pragma once
#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string_view>

// Unicode 17.0 Emoji and Emoji_Presentation, generated from the pinned Unicode
// properties (Unicode 17.0 via Node property escapes). No runtime ICU dependency.
// Unicode License v3, see third_party/runtime-distribution/licenses/unicode-license.txt.
namespace fusion::tsf::emoji {
struct Range {
  unsigned lo, hi;
  bool default_colour;
};
inline constexpr Range ranges[] = {
    {0x23, 0x23, false},       {0x2a, 0x2a, false},       {0x30, 0x39, false},
    {0xa9, 0xa9, false},       {0xae, 0xae, false},       {0x203c, 0x203c, false},
    {0x2049, 0x2049, false},   {0x2122, 0x2122, false},   {0x2139, 0x2139, false},
    {0x2194, 0x2199, false},   {0x21a9, 0x21aa, false},   {0x231a, 0x231b, true},
    {0x2328, 0x2328, false},   {0x23cf, 0x23cf, false},   {0x23e9, 0x23ec, true},
    {0x23ed, 0x23ef, false},   {0x23f0, 0x23f0, true},    {0x23f1, 0x23f2, false},
    {0x23f3, 0x23f3, true},    {0x23f8, 0x23fa, false},   {0x24c2, 0x24c2, false},
    {0x25aa, 0x25ab, false},   {0x25b6, 0x25b6, false},   {0x25c0, 0x25c0, false},
    {0x25fb, 0x25fc, false},   {0x25fd, 0x25fe, true},    {0x2600, 0x2604, false},
    {0x260e, 0x260e, false},   {0x2611, 0x2611, false},   {0x2614, 0x2615, true},
    {0x2618, 0x2618, false},   {0x261d, 0x261d, false},   {0x2620, 0x2620, false},
    {0x2622, 0x2623, false},   {0x2626, 0x2626, false},   {0x262a, 0x262a, false},
    {0x262e, 0x262f, false},   {0x2638, 0x263a, false},   {0x2640, 0x2640, false},
    {0x2642, 0x2642, false},   {0x2648, 0x2653, true},    {0x265f, 0x2660, false},
    {0x2663, 0x2663, false},   {0x2665, 0x2666, false},   {0x2668, 0x2668, false},
    {0x267b, 0x267b, false},   {0x267e, 0x267e, false},   {0x267f, 0x267f, true},
    {0x2692, 0x2692, false},   {0x2693, 0x2693, true},    {0x2694, 0x2697, false},
    {0x2699, 0x2699, false},   {0x269b, 0x269c, false},   {0x26a0, 0x26a0, false},
    {0x26a1, 0x26a1, true},    {0x26a7, 0x26a7, false},   {0x26aa, 0x26ab, true},
    {0x26b0, 0x26b1, false},   {0x26bd, 0x26be, true},    {0x26c4, 0x26c5, true},
    {0x26c8, 0x26c8, false},   {0x26ce, 0x26ce, true},    {0x26cf, 0x26cf, false},
    {0x26d1, 0x26d1, false},   {0x26d3, 0x26d3, false},   {0x26d4, 0x26d4, true},
    {0x26e9, 0x26e9, false},   {0x26ea, 0x26ea, true},    {0x26f0, 0x26f1, false},
    {0x26f2, 0x26f3, true},    {0x26f4, 0x26f4, false},   {0x26f5, 0x26f5, true},
    {0x26f7, 0x26f9, false},   {0x26fa, 0x26fa, true},    {0x26fd, 0x26fd, true},
    {0x2702, 0x2702, false},   {0x2705, 0x2705, true},    {0x2708, 0x2709, false},
    {0x270a, 0x270b, true},    {0x270c, 0x270d, false},   {0x270f, 0x270f, false},
    {0x2712, 0x2712, false},   {0x2714, 0x2714, false},   {0x2716, 0x2716, false},
    {0x271d, 0x271d, false},   {0x2721, 0x2721, false},   {0x2728, 0x2728, true},
    {0x2733, 0x2734, false},   {0x2744, 0x2744, false},   {0x2747, 0x2747, false},
    {0x274c, 0x274c, true},    {0x274e, 0x274e, true},    {0x2753, 0x2755, true},
    {0x2757, 0x2757, true},    {0x2763, 0x2764, false},   {0x2795, 0x2797, true},
    {0x27a1, 0x27a1, false},   {0x27b0, 0x27b0, true},    {0x27bf, 0x27bf, true},
    {0x2934, 0x2935, false},   {0x2b05, 0x2b07, false},   {0x2b1b, 0x2b1c, true},
    {0x2b50, 0x2b50, true},    {0x2b55, 0x2b55, true},    {0x3030, 0x3030, false},
    {0x303d, 0x303d, false},   {0x3297, 0x3297, false},   {0x3299, 0x3299, false},
    {0x1f004, 0x1f004, true},  {0x1f0cf, 0x1f0cf, true},  {0x1f170, 0x1f171, false},
    {0x1f17e, 0x1f17f, false}, {0x1f18e, 0x1f18e, true},  {0x1f191, 0x1f19a, true},
    {0x1f1e6, 0x1f1ff, true},  {0x1f201, 0x1f201, true},  {0x1f202, 0x1f202, false},
    {0x1f21a, 0x1f21a, true},  {0x1f22f, 0x1f22f, true},  {0x1f232, 0x1f236, true},
    {0x1f237, 0x1f237, false}, {0x1f238, 0x1f23a, true},  {0x1f250, 0x1f251, true},
    {0x1f300, 0x1f320, true},  {0x1f321, 0x1f321, false}, {0x1f324, 0x1f32c, false},
    {0x1f32d, 0x1f335, true},  {0x1f336, 0x1f336, false}, {0x1f337, 0x1f37c, true},
    {0x1f37d, 0x1f37d, false}, {0x1f37e, 0x1f393, true},  {0x1f396, 0x1f397, false},
    {0x1f399, 0x1f39b, false}, {0x1f39e, 0x1f39f, false}, {0x1f3a0, 0x1f3ca, true},
    {0x1f3cb, 0x1f3ce, false}, {0x1f3cf, 0x1f3d3, true},  {0x1f3d4, 0x1f3df, false},
    {0x1f3e0, 0x1f3f0, true},  {0x1f3f3, 0x1f3f3, false}, {0x1f3f4, 0x1f3f4, true},
    {0x1f3f5, 0x1f3f5, false}, {0x1f3f7, 0x1f3f7, false}, {0x1f3f8, 0x1f43e, true},
    {0x1f43f, 0x1f43f, false}, {0x1f440, 0x1f440, true},  {0x1f441, 0x1f441, false},
    {0x1f442, 0x1f4fc, true},  {0x1f4fd, 0x1f4fd, false}, {0x1f4ff, 0x1f53d, true},
    {0x1f549, 0x1f54a, false}, {0x1f54b, 0x1f54e, true},  {0x1f550, 0x1f567, true},
    {0x1f56f, 0x1f570, false}, {0x1f573, 0x1f579, false}, {0x1f57a, 0x1f57a, true},
    {0x1f587, 0x1f587, false}, {0x1f58a, 0x1f58d, false}, {0x1f590, 0x1f590, false},
    {0x1f595, 0x1f596, true},  {0x1f5a4, 0x1f5a4, true},  {0x1f5a5, 0x1f5a5, false},
    {0x1f5a8, 0x1f5a8, false}, {0x1f5b1, 0x1f5b2, false}, {0x1f5bc, 0x1f5bc, false},
    {0x1f5c2, 0x1f5c4, false}, {0x1f5d1, 0x1f5d3, false}, {0x1f5dc, 0x1f5de, false},
    {0x1f5e1, 0x1f5e1, false}, {0x1f5e3, 0x1f5e3, false}, {0x1f5e8, 0x1f5e8, false},
    {0x1f5ef, 0x1f5ef, false}, {0x1f5f3, 0x1f5f3, false}, {0x1f5fa, 0x1f5fa, false},
    {0x1f5fb, 0x1f64f, true},  {0x1f680, 0x1f6c5, true},  {0x1f6cb, 0x1f6cb, false},
    {0x1f6cc, 0x1f6cc, true},  {0x1f6cd, 0x1f6cf, false}, {0x1f6d0, 0x1f6d2, true},
    {0x1f6d5, 0x1f6d8, true},  {0x1f6dc, 0x1f6df, true},  {0x1f6e0, 0x1f6e5, false},
    {0x1f6e9, 0x1f6e9, false}, {0x1f6eb, 0x1f6ec, true},  {0x1f6f0, 0x1f6f0, false},
    {0x1f6f3, 0x1f6f3, false}, {0x1f6f4, 0x1f6fc, true},  {0x1f7e0, 0x1f7eb, true},
    {0x1f7f0, 0x1f7f0, true},  {0x1f90c, 0x1f93a, true},  {0x1f93c, 0x1f945, true},
    {0x1f947, 0x1f9ff, true},  {0x1fa70, 0x1fa7c, true},  {0x1fa80, 0x1fa8a, true},
    {0x1fa8e, 0x1fac6, true},  {0x1fac8, 0x1fac8, true},  {0x1facd, 0x1fadc, true},
    {0x1fadf, 0x1faea, true},  {0x1faef, 0x1faf8, true}};
inline const Range *property(unsigned cp) {
  if ((cp < 0xa9 && cp != '#' && cp != '*' && (cp < '0' || cp > '9')) ||
      (cp > 0x3299 && cp < 0x1f000))
    return nullptr;
  auto r = std::lower_bound(std::begin(ranges), std::end(ranges), cp,
                            [](Range a, unsigned b) { return a.hi < b; });
  return r != std::end(ranges) && r->lo <= cp ? r : nullptr;
}
inline bool keep_text(unsigned c) {
  if (c == '#' || c == '*' || (c >= '0' && c <= '9') || (c >= 0x2190 && c <= 0x21ff) ||
      (c >= 0x25fb && c <= 0x25fe))
    return true;
  switch (c) {
  case 0xa9:
  case 0xae:
  case 0x2122:
  case 0x2139:
  case 0x203c:
  case 0x2049:
  case 0x24c2:
  case 0x3030:
  case 0x303d:
  case 0x3297:
  case 0x3299:
  case 0x25aa:
  case 0x25ab:
  case 0x25b6:
  case 0x25c0:
  case 0x2611:
  case 0x2714:
  case 0x2716:
  case 0x2640:
  case 0x2642:
  case 0x26a7:
    return true;
  default:
    return false;
  }
}
struct Cluster {
  size_t length;
  bool colour, request;
};
inline bool regional(unsigned c) { return c >= 0x1f1e6 && c <= 0x1f1ff; }
// Both UTF-8 wrapping and UTF-16 painting supply a one-scalar reader.
template <class Reader> Cluster cluster(unsigned first, size_t len, Reader read) {
  auto at = len;
  bool text = false, vs = false, sequence = false;
  for (;;) {
    unsigned c = 0;
    auto n = read(at, c);
    if (!n)
      break;
    if (c == 0xfe0e)
      text = true;
    else if (c == 0xfe0f)
      vs = true;
    else if (c == 0x200d && property(first)) {
      unsigned joined = 0;
      auto more = read(at + n, joined);
      if (!more)
        break;
      n += more;
      sequence = true;
    } else if ((c >= 0x1f3fb && c <= 0x1f3ff) || c == 0x20e3 || (c >= 0xe0020 && c <= 0xe007f) ||
               (at == len && regional(first) && regional(c)))
      sequence = true;
    else
      break;
    at += n;
  }
  if (first >= 0xd800 && first <= 0xdfff)
    return {len, false, false};
  auto p = property(first);
  bool colour = !text && p && (vs || sequence || !keep_text(first));
  return {at, colour, colour && !vs && p && !p->default_colour && !sequence};
}
inline size_t scalar(std::wstring_view s, size_t i, unsigned &c) {
  if (i >= s.size())
    return 0;
  c = s[i];
  if (c >= 0xd800 && c <= 0xdbff && i + 1 < s.size() && s[i + 1] >= 0xdc00 && s[i + 1] <= 0xdfff) {
    c = 0x10000 + ((c - 0xd800) << 10) + (s[i + 1] - 0xdc00);
    return 2;
  }
  return 1;
}
inline Cluster next(std::wstring_view s) {
  unsigned c = 0;
  auto n = scalar(s, 0, c);
  return cluster(c, n, [&](size_t i, unsigned &v) { return scalar(s, i, v); });
}
// Merge consecutive text into one GDI run, preserving shaping and kerning.
inline Cluster run(std::wstring_view s) {
  size_t i = 0;
  while (i < s.size()) {
    auto part = next(s.substr(i));
    if (part.colour)
      return i ? Cluster{i, false, false} : part;
    i += part.length;
  }
  return {i, false, false};
}
} // namespace fusion::tsf::emoji
