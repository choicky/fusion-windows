#include "tsf/candidate_view.hpp"

#include "tsf/candidate_view_internal.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace fusion::tsf {
namespace detail = candidate_view_detail;

namespace {

// Every owned GDI object is released by the caller; stock objects are never deleted.
struct ScopedBrush {
  HBRUSH handle = nullptr;
  explicit ScopedBrush(COLORREF color) : handle(CreateSolidBrush(color)) {}
  ~ScopedBrush() {
    if (handle != nullptr)
      DeleteObject(handle);
  }
  ScopedBrush(const ScopedBrush &) = delete;
  ScopedBrush &operator=(const ScopedBrush &) = delete;
};

struct ScopedPen {
  HPEN handle = nullptr;
  explicit ScopedPen(COLORREF color, int width = 1)
      : handle(CreatePen(PS_SOLID, (std::max)(1, width), color)) {}
  ~ScopedPen() {
    if (handle != nullptr)
      DeleteObject(handle);
  }
  ScopedPen(const ScopedPen &) = delete;
  ScopedPen &operator=(const ScopedPen &) = delete;
};

void fill_rect(HDC dc, const LayoutRect &rect, COLORREF color) {
  if (rect.empty())
    return;
  ScopedBrush brush(color);
  RECT cell = detail::to_rect(rect);
  if (brush.handle != nullptr)
    FillRect(dc, &cell, brush.handle);
}

void draw_rounded_surface(HDC dc, const LayoutRect &rect, COLORREF fill, COLORREF border,
                          int radius, bool rounded) {
  if (rect.empty())
    return;
  RECT cell = detail::to_rect(rect);
  ScopedBrush brush(fill);
  ScopedPen pen(border);
  HGDIOBJ previous_brush = SelectObject(dc, brush.handle);
  HGDIOBJ previous_pen = SelectObject(dc, pen.handle);
  if (rounded)
    RoundRect(dc, cell.left, cell.top, cell.right, cell.bottom, radius * 2, radius * 2);
  else
    Rectangle(dc, cell.left, cell.top, cell.right, cell.bottom);
  SelectObject(dc, previous_brush);
  SelectObject(dc, previous_pen);
}

void draw_text(HDC dc, const std::wstring &text, const LayoutRect &rect, COLORREF color,
               UINT format) {
  if (rect.empty() || text.empty())
    return;
  SetTextColor(dc, color);
  RECT cell = detail::to_rect(rect);
  DrawTextW(dc, text.c_str(), -1, &cell, format | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
}

// Drawn chevrons (not text glyphs): an unavailable direction keeps its paint geometry and
// is dimmed, but never gets an actionable hit rectangle.
void draw_chevron(HDC dc, const LayoutRect &rect, bool left, COLORREF color, int stroke) {
  if (rect.empty())
    return;
  const int cx = (rect.left + rect.right) / 2;
  const int cy = (rect.top + rect.bottom) / 2;
  const int reach = (std::max)(2, (std::min)(rect.right - rect.left, rect.bottom - rect.top) / 4);
  ScopedPen pen(color, stroke);
  HGDIOBJ previous = SelectObject(dc, pen.handle);
  const int tip = left ? cx - reach / 2 : cx + reach / 2;
  const int heel = left ? cx + reach / 2 : cx - reach / 2;
  MoveToEx(dc, heel, cy - reach, nullptr);
  LineTo(dc, tip, cy);
  LineTo(dc, heel, cy + reach);
  SelectObject(dc, previous);
}

// A simple gear silhouette: a ring and eight radial teeth, all inside `rect`.
void draw_gear(HDC dc, const LayoutRect &rect, COLORREF color, int stroke) {
  if (rect.empty())
    return;
  const int cx = (rect.left + rect.right) / 2;
  const int cy = (rect.top + rect.bottom) / 2;
  const int radius = (std::max)(2, (std::min)(rect.right - rect.left, rect.bottom - rect.top) / 4);
  ScopedPen pen(color, stroke);
  HGDIOBJ previous = SelectObject(dc, pen.handle);
  Ellipse(dc, cx - radius, cy - radius, cx + radius, cy + radius);
  for (int i = 0; i < 8; ++i) {
    const double angle = i * 3.14159265358979323846 / 4.0;
    const int x1 = cx + static_cast<int>(radius * 1.15 * std::cos(angle));
    const int y1 = cy + static_cast<int>(radius * 1.15 * std::sin(angle));
    const int x2 = cx + static_cast<int>(radius * 1.65 * std::cos(angle));
    const int y2 = cy + static_cast<int>(radius * 1.65 * std::sin(angle));
    MoveToEx(dc, x1, y1, nullptr);
    LineTo(dc, x2, y2);
  }
  SelectObject(dc, previous);
}

} // namespace

void CandidateView::draw(HDC dc) {
  RECT bounds{};
  GetClientRect(hwnd_, &bounds);
  const CandidatePalette &palette = palette_;
  const LayoutMetrics metrics = layout_metrics_for(line_height_, dpi_);
  fill_rect(dc, LayoutRect{0, 0, bounds.right, bounds.bottom}, palette.background);
  // One-pixel outline inside the client area; rounded on Windows 11, square on Windows 10
  // and in High Contrast. No compositor effect is required for legibility.
  draw_rounded_surface(dc, LayoutRect{0, 0, bounds.right, bounds.bottom}, palette.background,
                       palette.border, metrics.corner_radius,
                       palette.rounded && !palette.high_contrast);
  SetBkMode(dc, TRANSPARENT);
  HGDIOBJ previous_font = SelectObject(dc, font_for(page_.font, dpi_));
  const LayoutMeasure measure = layout_measure(dc);

  // Panel text rows (classic-ui upper: auxUp + panel preedit; lower: auxDown).
  draw_text(dc, detail::to_wide(panel_upper_text(page_)), layout_.upper, palette.text,
            DT_LEFT | DT_END_ELLIPSIS);
  draw_text(dc, detail::to_wide(page_.aux_down), layout_.lower, palette.text,
            DT_LEFT | DT_END_ELLIPSIS);

  // Chevron group, separator and gear: ordered left to right, with dimmed paint geometry
  // for unavailable directions and no action in gaps or separators.
  const int stroke = (std::max)(1, metrics.border);
  draw_chevron(dc, layout_.prev_paint, true,
               page_.has_prev ? palette.icon : palette.disabled, stroke);
  draw_chevron(dc, layout_.next_paint, false,
               page_.has_next ? palette.icon : palette.disabled, stroke);
  fill_rect(dc, layout_.separator, palette.border);
  if (tray_available_)
    draw_gear(dc, layout_.gear, palette.icon, stroke);

  for (std::size_t index = 0; index < page_.entries.size() && index < layout_.slots.size();
       ++index) {
    const LayoutRect &slot = layout_.slots[index];
    if (slot.empty())
      continue; // placeholder: index preserved, nothing drawn
    const CandidateEntry &entry = page_.entries[index];
    const bool selected = static_cast<std::int32_t>(index) == page_.cursor_index;
    if (selected) {
      // Opaque rounded accent block; the hit rectangle stays rectangular and unchanged.
      draw_rounded_surface(dc, slot, palette.selection, palette.selection,
                           metrics.selection_radius, true);
    }
    const SlotDisplayRuns runs = slot_display_runs(entry, measure);
    const LayoutRect text_cell = layout_.text_rect(index);
    int x = text_cell.left;
    const int right = text_cell.right;
    if (!runs.index.empty()) {
      HGDIOBJ previous_index = SelectObject(dc, index_font_);
      draw_text(dc, detail::to_wide(runs.index),
                LayoutRect{x, text_cell.top, right, text_cell.bottom},
                selected ? palette.on_selection : palette.index, DT_LEFT);
      x += runs.index_width;
      if (runs.gap_width > 0)
        draw_text(dc, L" ", LayoutRect{x, text_cell.top, right, text_cell.bottom},
                  selected ? palette.on_selection : palette.index, DT_LEFT);
      x += runs.gap_width;
      SelectObject(dc, previous_index);
    }
    const int body_width = (std::max)(0, right - x);
    const std::wstring body = detail::to_wide(runs.body);
    SIZE body_extent{};
    GetTextExtentPoint32W(dc, body.c_str(), static_cast<int>(body.size()), &body_extent);
    draw_text(dc, body, LayoutRect{x, text_cell.top, right, text_cell.bottom},
              selected ? palette.on_selection : palette.text, DT_LEFT | DT_END_ELLIPSIS);
    // A comment is drawn only beside a complete main text: once the main text itself is
    // ellipsized, there is no honest place to put it, and the full-text box carries both.
    if (!runs.comment.empty() && body_extent.cx <= body_width) {
      const int comment_left = x + body_extent.cx + runs.space_width;
      if (comment_left < right) {
        draw_text(dc, detail::to_wide(runs.comment),
                  LayoutRect{comment_left, text_cell.top, right, text_cell.bottom},
                  selected ? palette.on_selection : palette.comment, DT_LEFT | DT_END_ELLIPSIS);
      }
    }
  }
  // A hidden-row bar inside the candidate area's own edge padding says which way the rest
  // of the page continues; it is decoration only and never obscures text.
  if (layout_.total_rows > layout_.visible_rows) {
    const int bar = (std::max)(1, metrics.hidden_bar);
    const LayoutRect *first = nullptr;
    const LayoutRect *last = nullptr;
    for (const auto &slot : layout_.slots) {
      if (slot.empty())
        continue;
      if (first == nullptr || slot.top < first->top)
        first = &slot;
      if (last == nullptr || slot.bottom > last->bottom)
        last = &slot;
    }
    if (first != nullptr && last != nullptr) {
      if (layout_.rows_hidden_above())
        fill_rect(dc, LayoutRect{first->left, first->top, first->right, first->top + bar},
                  palette.indicator);
      if (layout_.rows_hidden_below())
        fill_rect(dc, LayoutRect{last->left, last->bottom - bar, last->right, last->bottom},
                  palette.indicator);
    }
  }

  if (previous_font != nullptr)
    SelectObject(dc, previous_font);
}

} // namespace fusion::tsf
