#include "tsf/candidate_view.hpp"

#include "tsf/candidate_view_internal.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace fusion::tsf {
namespace detail = candidate_view_detail;

namespace {

// Auxiliary text rows and any remaining vertical centring use DrawText's own line box.
void draw_text(HDC dc, const std::wstring &text, const LayoutRect &rect, COLORREF color,
               UINT format) {
  if (rect.empty() || text.empty())
    return;
  SetTextColor(dc, color);
  RECT cell = detail::to_rect(rect);
  DrawTextW(dc, text.c_str(), -1, &cell, format | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
}

// Slot text is positioned by its baseline so the smaller index, candidate body and comment
// share one baseline. DrawText's DT_TOP puts the font's ascent below the rect top.
void draw_text_at_baseline(HDC dc, const std::wstring &text, int left, int right,
                           int text_bottom, int top, COLORREF color, UINT format) {
  if (text.empty() || right <= left)
    return;
  SetTextColor(dc, color);
  RECT cell{left, top, right, text_bottom};
  DrawTextW(dc, text.c_str(), -1, &cell, format | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
}

void draw_chevron(HDC dc, const LayoutRect &cell, bool left, COLORREF color, COLORREF background,
                  int dpi, detail::ShapeMaskCache &cache) {
  if (cell.empty())
    return;
  const int width = cell.right - cell.left;
  const int height = cell.bottom - cell.top;
  const double base = static_cast<double>(dpi) / 96.0;
  // 96-DPI chevron: half width 2, half height 4, stroke 1.5 (half stroke 0.75).
  const double fit_width = static_cast<double>(width) / (2.0 * (2.0 + 0.75));
  const double fit_height = static_cast<double>(height) / (2.0 * (4.0 + 0.75));
  const double scale = (std::min)({base, fit_width, fit_height});
  if (scale <= 0.0)
    return;
  detail::ShapeMaskSpec spec;
  spec.kind = left ? detail::ShapeMaskKind::ChevronLeft : detail::ShapeMaskKind::ChevronRight;
  spec.width = width;
  spec.height = height;
  spec.scale_q8 = static_cast<int>(std::lround(scale * 256.0));
  const auto &mask = cache.get(spec);
  detail::blend_shape_mask(dc, cell.left, cell.top, mask, color, background);
}

// Filled gear silhouette with a transparent centre: body radius 5.2, outer radius 7, hole
// radius 2.3 and eight teeth at 45-degree steps, scaled by DPI and centred in the icon cell.
// When the cell is smaller than the shape, the whole shape is scaled down to fit.
void draw_gear(HDC dc, const LayoutRect &cell, COLORREF color, COLORREF background, int dpi,
               detail::ShapeMaskCache &cache) {
  if (cell.empty())
    return;
  const int width = cell.right - cell.left;
  const int height = cell.bottom - cell.top;
  const double base = static_cast<double>(dpi) / 96.0;
  const double fit = static_cast<double>((std::min)(width, height)) / 14.0;
  const double scale = (std::min)(base, fit);
  if (scale <= 0.0)
    return;
  detail::ShapeMaskSpec spec;
  spec.kind = detail::ShapeMaskKind::Gear;
  spec.width = width;
  spec.height = height;
  spec.scale_q8 = static_cast<int>(std::lround(scale * 256.0));
  const auto &mask = cache.get(spec);
  detail::blend_shape_mask(dc, cell.left, cell.top, mask, color, background);
}

void draw_selection(HDC dc, const LayoutRect &rect, COLORREF fill, COLORREF background,
                    int radius, detail::ShapeMaskCache &cache) {
  if (dc == nullptr || rect.empty())
    return;
  const int width = rect.right - rect.left;
  const int height = rect.bottom - rect.top;
  const int limit = (std::max)(0, (std::min)(width, height) / 2);
  const int r = (std::clamp)(radius, 0, limit);
  if (r <= 0) {
    detail::fill_rect(dc, rect, fill);
    return;
  }
  // The selection block changes width on almost every key, so only one radius x radius
  // corner tile is rasterised (keyed by radius) and mirrored to the four corners; the rest
  // of the block is solid. The composed pixels equal the full rounded-rectangle mask.
  detail::ShapeMaskSpec spec;
  spec.kind = detail::ShapeMaskKind::Corner;
  spec.width = r;
  spec.height = r;
  spec.radius = r;
  const auto &tile = cache.get(spec);
  detail::blend_shape_mask(dc, rect.left, rect.top, tile, fill, background, false, false);
  detail::blend_shape_mask(dc, rect.right - r, rect.top, tile, fill, background, true, false);
  detail::blend_shape_mask(dc, rect.left, rect.bottom - r, tile, fill, background, false, true);
  detail::blend_shape_mask(dc, rect.right - r, rect.bottom - r, tile, fill, background, true,
                           true);
  if (width > 2 * r) {
    detail::fill_rect(dc, LayoutRect{rect.left + r, rect.top, rect.right - r, rect.top + r},
                      fill);
    detail::fill_rect(dc,
                      LayoutRect{rect.left + r, rect.bottom - r, rect.right - r, rect.bottom},
                      fill);
  }
  if (height > 2 * r) {
    detail::fill_rect(dc,
                      LayoutRect{rect.left, rect.top + r, rect.right, rect.bottom - r}, fill);
  }
}

} // namespace

void CandidateView::paint_panel_surface(HDC dc) { draw(dc); }

void CandidateView::draw(HDC dc) {
  RECT bounds{};
  GetClientRect(hwnd_, &bounds);
  const CandidatePalette &palette = palette_;
  const LayoutMetrics metrics = layout_metrics_for(line_height_, dpi_);
  detail::paint_surface(
      dc, LayoutRect{0, 0, bounds.right, bounds.bottom}, palette.background, palette.border,
      metrics.corner_radius, palette.rounded && rounded_applied(), [&]() {
        SetBkMode(dc, TRANSPARENT);
        HGDIOBJ previous_font = SelectObject(dc, font_for(page_.font, dpi_));
        const LayoutMeasure measure = layout_measure(dc);
        if (shape_cache_ == nullptr)
          shape_cache_ = new detail::ShapeMaskCache();

        // Panel text rows (classic-ui upper: auxUp + panel preedit; lower: auxDown).
        draw_text(dc, detail::to_wide(panel_upper_text(page_)), layout_.upper, palette.text,
                  DT_LEFT | DT_END_ELLIPSIS);
        draw_text(dc, detail::to_wide(page_.aux_down), layout_.lower, palette.text,
                  DT_LEFT | DT_END_ELLIPSIS);

        // Chevron group, separator and gear: ordered left to right, with dimmed paint geometry
        // for unavailable directions and no action in gaps or separators.
        draw_chevron(dc, layout_.prev_paint, true,
                     page_.has_prev ? palette.icon : palette.disabled, palette.background, dpi_,
                     *shape_cache_);
        draw_chevron(dc, layout_.next_paint, false,
                     page_.has_next ? palette.icon : palette.disabled, palette.background, dpi_,
                     *shape_cache_);
        detail::fill_rect(dc, layout_.separator, palette.border);
        if (tray_available_)
          draw_gear(dc, layout_.gear, palette.icon, palette.background, dpi_, *shape_cache_);

        const int line_height = (std::max)(1, line_height_);
        const int body_ascent = body_ascent_ > 0 ? body_ascent_ : line_height;
        const int index_ascent = index_ascent_ > 0 ? index_ascent_ : line_height;

        for (std::size_t index = 0; index < page_.entries.size() && index < layout_.slots.size();
             ++index) {
          const LayoutRect &slot = layout_.slots[index];
          if (slot.empty())
            continue; // placeholder: index preserved, nothing drawn
          const CandidateEntry &entry = page_.entries[index];
          const bool selected = static_cast<std::int32_t>(index) == page_.cursor_index;
          if (selected) {
            // Opaque rounded accent block, inset vertically so it never reaches the panel
            // outline; the slot and hit rectangle stay rectangular and unchanged.
            const LayoutRect block{slot.left, slot.top + metrics.selection_inset, slot.right,
                                   slot.bottom - metrics.selection_inset};
            if (block.bottom > block.top)
              draw_selection(dc, block, palette.selection, palette.background,
                             metrics.selection_radius, *shape_cache_);
          }
          const SlotDisplayRuns runs = slot_display_runs(entry, measure);
          const LayoutRect text_cell = layout_.text_rect(index);
          const int text_height = text_cell.bottom - text_cell.top;
          const int line_top = text_cell.top + (std::max)(0, (text_height - line_height) / 2);
          const int baseline = line_top + body_ascent;
          int x = text_cell.left;
          const int right = text_cell.right;
          if (!runs.index.empty()) {
            HGDIOBJ previous_index = SelectObject(dc, index_font_);
            draw_text_at_baseline(dc, detail::to_wide(runs.index), x, right, text_cell.bottom,
                                  baseline - index_ascent,
                                  text_color_for(palette, TextRole::Index, selected), DT_LEFT);
            x += runs.index_width + runs.gap_width;
            SelectObject(dc, previous_index);
          }
          const int body_width = (std::max)(0, right - x);
          const std::wstring body = detail::to_wide(runs.body);
          const int body_pixels = runs.body_width;
          const auto body_colour = text_color_for(palette, TextRole::Body, selected);
          if (!emoji_.paint(dc, body, x, line_top, right, body_colour, palette.high_contrast))
            draw_text_at_baseline(dc, body, x, right, text_cell.bottom, baseline - body_ascent,
                                  body_colour, DT_LEFT | DT_END_ELLIPSIS);
          // A comment is drawn only beside a complete main text: once the main text itself is
          // ellipsized, there is no honest place to put it, and the full-text box carries both.
          if (!runs.comment.empty() && body_pixels <= body_width) {
            const int comment_left = x + body_pixels + runs.space_width;
            if (comment_left < right) {
              const auto comment = detail::to_wide(runs.comment);
              const auto colour = text_color_for(palette, TextRole::Comment, selected);
              if (!emoji_.paint(dc, comment, comment_left, line_top, right, colour, palette.high_contrast))
                draw_text_at_baseline(dc, comment, comment_left, right, text_cell.bottom,
                                      baseline - body_ascent, colour, DT_LEFT | DT_END_ELLIPSIS);
            }
          }
        }
        // A hidden-row bar inside the candidate area's own edge padding says which way the
        // rest of the page continues; it spans the whole candidate area, is decoration only
        // and never touches text, the selection block or the panel border.
        if (layout_.total_rows > layout_.visible_rows) {
          bool any = false;
          int left = 0;
          int right = 0;
          int first_top = 0;
          int last_bottom = 0;
          for (const auto &slot : layout_.slots) {
            if (slot.empty())
              continue;
            if (!any) {
              any = true;
              left = slot.left;
              right = slot.right;
              first_top = slot.top;
              last_bottom = slot.bottom;
              continue;
            }
            left = (std::min)(left, slot.left);
            right = (std::max)(right, slot.right);
            first_top = (std::min)(first_top, slot.top);
            last_bottom = (std::max)(last_bottom, slot.bottom);
          }
          if (any) {
            const int bar = (std::max)(1, metrics.hidden_bar);
            const int inset = (std::max)(0, metrics.selection_inset);
            const int border = (std::max)(1, metrics.border);
            if (layout_.rows_hidden_above()) {
              const int selection_top = first_top + inset;
              const int limit_top = (std::max)(first_top, border);
              const int top = (std::max)(limit_top, selection_top - bar);
              const int bottom = (std::min)(selection_top, top + bar);
              if (bottom > top)
                detail::fill_rect(dc, LayoutRect{left, top, right, bottom}, palette.indicator);
            }
            if (layout_.rows_hidden_below()) {
              const int selection_bottom = last_bottom - inset;
              const int limit_bottom =
                  (std::min)(last_bottom, static_cast<int>(bounds.bottom) - border);
              const int top = (std::max)(selection_bottom, limit_bottom - bar);
              const int bottom = (std::min)(limit_bottom, top + bar);
              if (bottom > top)
                detail::fill_rect(dc, LayoutRect{left, top, right, bottom}, palette.indicator);
            }
          }
        }

        if (previous_font != nullptr)
          SelectObject(dc, previous_font);
      });
}

} // namespace fusion::tsf
