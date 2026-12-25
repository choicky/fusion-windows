#pragma once

// Private R75 shape rasteriser shared by the candidate panel painter only.
//
// Every drawn control shape (gear, chevrons and the rounded selection block) is rasterised
// into an 8x supersampled coverage mask, averaged down and blended with the actual
// background. No GDI+, Direct2D or process-wide library state is used, and GDI text paths are
// not involved: the mask is written with SetDIBitsToDevice into the target HDC.

#include "tsf/candidate_layout.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace fusion::tsf::candidate_view_detail {

enum class ShapeMaskKind : std::uint8_t {
  Gear,
  ChevronLeft,
  ChevronRight,
  RoundedRect,
  Corner
};

struct ShapeMaskSpec {
  ShapeMaskKind kind = ShapeMaskKind::Gear;
  int width = 0;
  int height = 0;
  int scale_q8 = 256; // geometry scale (pixels per 96-DPI design unit) * 256
  int radius = 0;     // rounded-rectangle corner radius in pixels
  bool operator==(const ShapeMaskSpec &other) const {
    return kind == other.kind && width == other.width && height == other.height &&
           scale_q8 == other.scale_q8 && radius == other.radius;
  }
};

struct ShapeMask {
  int width = 0;
  int height = 0;
  std::vector<std::uint8_t> coverage; // row major, one byte per destination pixel
};

inline double point_segment_distance(double px, double py, double ax, double ay, double bx,
                                     double by) {
  const double vx = bx - ax;
  const double vy = by - ay;
  const double length_squared = vx * vx + vy * vy;
  double t = 0.0;
  if (length_squared > 0.0)
    t = (std::clamp)(((px - ax) * vx + (py - ay) * vy) / length_squared, 0.0, 1.0);
  const double dx = px - (ax + t * vx);
  const double dy = py - (ay + t * vy);
  return std::sqrt(dx * dx + dy * dy);
}

inline bool shape_contains(const ShapeMaskSpec &spec, double x, double y) {
  const double w = static_cast<double>(spec.width);
  const double h = static_cast<double>(spec.height);
  const double cx = w * 0.5;
  const double cy = h * 0.5;
  const double scale = static_cast<double>(spec.scale_q8) / 256.0;
  if (spec.kind == ShapeMaskKind::Corner) {
    // One top-left corner tile of a rounded rectangle whose corner radius is the tile
    // size. Mirrored by the painter, one radius-keyed tile serves all four corners.
    const double radius = static_cast<double>(spec.radius);
    if (x < 0.0 || y < 0.0 || x > radius || y > radius)
      return false;
    if (radius <= 0.0)
      return true;
    const double dx = radius - x;
    const double dy = radius - y;
    return dx * dx + dy * dy <= radius * radius;
  }
  if (spec.kind == ShapeMaskKind::RoundedRect) {
    if (x < 0.0 || y < 0.0 || x > w || y > h)
      return false;
    const double limit = (std::max)(0.0, (std::min)(w, h) * 0.5);
    const double radius = (std::clamp)(static_cast<double>(spec.radius), 0.0, limit);
    if (radius <= 0.0)
      return true;
    double dx = 0.0;
    double dy = 0.0;
    if (x < radius)
      dx = radius - x;
    else if (x > w - radius)
      dx = x - (w - radius);
    if (y < radius)
      dy = radius - y;
    else if (y > h - radius)
      dy = y - (h - radius);
    return dx * dx + dy * dy <= radius * radius;
  }
  if (scale <= 0.0)
    return false;
  if (spec.kind == ShapeMaskKind::Gear) {
    // 96-DPI design: body radius 5.2, outer radius 7, hole 2.3, eight teeth at 45 degrees.
    // Each tooth is a trapezoid from +/-0.27 rad at the body radius to +/-0.17 rad at the
    // outer radius.
    const double body = 5.2 * scale;
    const double outer = 7.0 * scale;
    const double hole = 2.3 * scale;
    const double dx = x - cx;
    const double dy = y - cy;
    const double r = std::sqrt(dx * dx + dy * dy);
    if (r > outer || r < hole)
      return false;
    if (r <= body)
      return true;
    constexpr double kStep = 3.14159265358979323846 / 4.0;
    const double angle = std::atan2(dy, dx);
    const double nearest = std::floor(angle / kStep + 0.5) * kStep;
    const double diff = std::fabs(angle - nearest);
    const double t = (r - body) / (outer - body);
    const double half_angle = 0.27 + (0.17 - 0.27) * t;
    return diff <= half_angle;
  }
  // Chevron: 96-DPI design with stroke 1.5, half height 4, half width 2 and round joins.
  const bool left = spec.kind == ShapeMaskKind::ChevronLeft;
  const double half_width = 2.0 * scale;
  const double half_height = 4.0 * scale;
  const double half_stroke = 0.75 * scale;
  const double direction = left ? 1.0 : -1.0;
  const double tip_x = cx - direction * half_width;
  const double arm_x = cx + direction * half_width;
  const double top_y = cy - half_height;
  const double bottom_y = cy + half_height;
  const double first = point_segment_distance(x, y, arm_x, top_y, tip_x, cy);
  const double second = point_segment_distance(x, y, tip_x, cy, arm_x, bottom_y);
  return (std::min)(first, second) <= half_stroke;
}

inline ShapeMask rasterize_shape_mask(const ShapeMaskSpec &spec) {
  ShapeMask mask;
  mask.width = (std::max)(0, spec.width);
  mask.height = (std::max)(0, spec.height);
  if (mask.width == 0 || mask.height == 0)
    return mask;
  mask.coverage.assign(static_cast<std::size_t>(mask.width) *
                           static_cast<std::size_t>(mask.height),
                       0);
  constexpr int kSuperSample = 8;
  constexpr int kTotalSamples = kSuperSample * kSuperSample;
  const double step = 1.0 / static_cast<double>(kSuperSample);
  for (int y = 0; y < mask.height; ++y) {
    for (int x = 0; x < mask.width; ++x) {
      int hits = 0;
      for (int sy = 0; sy < kSuperSample; ++sy) {
        const double sample_y = static_cast<double>(y) + (static_cast<double>(sy) + 0.5) * step;
        for (int sx = 0; sx < kSuperSample; ++sx) {
          const double sample_x =
              static_cast<double>(x) + (static_cast<double>(sx) + 0.5) * step;
          if (shape_contains(spec, sample_x, sample_y))
            ++hits;
        }
      }
      // Average the 8x8 samples to one coverage byte.
      mask.coverage[static_cast<std::size_t>(y) * static_cast<std::size_t>(mask.width) +
                    static_cast<std::size_t>(x)] =
          static_cast<std::uint8_t>((hits * 255 + kTotalSamples / 2) / kTotalSamples);
    }
  }
  return mask;
}

class ShapeMaskCache {
public:
  const ShapeMask &get(const ShapeMaskSpec &spec) {
    for (const auto &entry : entries_) {
      if (entry.spec == spec)
        return entry.mask;
    }
    if (entries_.size() >= kMaxEntries)
      entries_.erase(entries_.begin());
    ShapeMask mask = rasterize_shape_mask(spec);
    entries_.push_back(Entry{spec, std::move(mask)});
    return entries_.back().mask;
  }
  void clear() { entries_.clear(); }
  std::size_t size() const { return entries_.size(); }

private:
  struct Entry {
    ShapeMaskSpec spec;
    ShapeMask mask;
  };
  std::vector<Entry> entries_;
  static constexpr std::size_t kMaxEntries = 64;
};

// Blend the antialiased coverage mask over the actual background and write the result into
// the destination HDC. Only pixels with non-zero coverage are written: the background pixels
// of a mask must not erase the panel outline or anything else underneath it. No GDI object
// is created: a small 32-bit DIB for each contiguous non-zero run is handed straight to
// SetDIBitsToDevice. `flip_x`/`flip_y` mirror the mask so one corner tile can serve all four
// corners.
inline void blend_shape_mask(HDC dc, int dest_left, int dest_top, const ShapeMask &mask,
                             COLORREF foreground, COLORREF background, bool flip_x = false,
                             bool flip_y = false) {
  if (dc == nullptr || mask.width <= 0 || mask.height <= 0)
    return;
  const int fr = GetRValue(foreground);
  const int fg = GetGValue(foreground);
  const int fb = GetBValue(foreground);
  const int br = GetRValue(background);
  const int bg = GetGValue(background);
  const int bb = GetBValue(background);
  const int width = mask.width;
  const int height = mask.height;
  std::vector<std::uint32_t> run_pixels(static_cast<std::size_t>(width));
  const auto mix = [](int top, int bottom, int alpha) {
    return (top * alpha + bottom * (255 - alpha) + 127) / 255;
  };
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  for (int row = 0; row < height; ++row) {
    const int source_row = flip_y ? height - 1 - row : row;
    const std::size_t source_base =
        static_cast<std::size_t>(source_row) * static_cast<std::size_t>(width);
    const auto coverage_at = [&](int column) {
      const int source_column = flip_x ? width - 1 - column : column;
      return static_cast<int>(mask.coverage[source_base + static_cast<std::size_t>(source_column)]);
    };
    int column = 0;
    while (column < width) {
      while (column < width && coverage_at(column) == 0)
        ++column;
      if (column >= width)
        break;
      const int run_start = column;
      int run_length = 0;
      while (column < width) {
        const int alpha = coverage_at(column);
        if (alpha == 0)
          break;
        int r = br;
        int g = bg;
        int b = bb;
        if (alpha == 255) {
          r = fr;
          g = fg;
          b = fb;
        } else {
          r = mix(fr, br, alpha);
          g = mix(fg, bg, alpha);
          b = mix(fb, bb, alpha);
        }
        run_pixels[static_cast<std::size_t>(run_length)] =
            (static_cast<std::uint32_t>(r) << 16) | (static_cast<std::uint32_t>(g) << 8) |
            static_cast<std::uint32_t>(b);
        ++run_length;
        ++column;
      }
      if (run_length <= 0)
        continue;
      info.bmiHeader.biWidth = run_length;
      info.bmiHeader.biHeight = 1;
      SetDIBitsToDevice(dc, dest_left + run_start, dest_top + row,
                        static_cast<DWORD>(run_length), 1, 0, 0, 0, 1, run_pixels.data(), &info,
                        DIB_RGB_COLORS);
    }
  }
}

} // namespace fusion::tsf::candidate_view_detail
