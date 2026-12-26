#pragma once

// Stage 5 candidate popup geometry, kept portable (no windows.h) so the
// display/index/hit-test contract is proven in the Mock-only tests and the Win32
// surface (candidate_view.cpp) only paints it.
//
// Rows follow the mature classic-ui panel (src/ui/classic/inputwindow.cpp at the
// pinned revision): an upper row with auxUp followed by the panel preedit, a
// lower row with auxDown, then the candidate slots. A candidate slot displays
// its smaller dotless index, then the candidate text and, when complete, one
// space plus the engine comment (classic-ui's spaceBetweenComment default).
// Every slot rect stays aligned with CandidatePage::entries[i] == CandidateList::candidate(i);
// a placeholder keeps its index with an empty, non-hit rect.
//
// Everything here is a device-pixel decision: the caller derives the metrics from the
// popup font's real text height at the target monitor's DPI (layout_metrics_for), so a
// slot is always at least as tall as the text it contains and the two layout directions
// differ only in how slots are arranged, never in whether text fits.
//
// R75 adds one shared geometry authority for the panel and the full-text detail box:
// metrics (including control sizes and corner radii), displayed text runs, control group
// placement for all three arrangements, and the detail wrapping rule. The one vertical
// capacity budget from R42 is unchanged.

#include "fusion/backend.hpp"
#include "tsf/emoji_runs.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace fusion::tsf {

struct LayoutRect {
  int left = 0;
  int top = 0;
  int right = 0;
  int bottom = 0;
  bool empty() const { return right <= left || bottom <= top; }
  bool contains(int x, int y) const {
    return !empty() && x >= left && x < right && y >= top && y < bottom;
  }
};

// Raw display pieces of one slot: main = "label text" (label omitted when empty),
// comment = the engine comment, drawn after main with one space. Kept unchanged for the
// projection, the detail text and the tests that assert raw joined strings; the *drawn*
// pieces come from slot_display_runs below.
inline std::string slot_main_text(const CandidateEntry &entry) {
  std::string value = entry.label;
  if (!value.empty())
    value += ' ';
  value += entry.text;
  return value;
}
inline std::string slot_full_text(const CandidateEntry &entry) {
  std::string value = slot_main_text(entry);
  if (!entry.comment.empty()) {
    value += ' ';
    value += entry.comment;
  }
  return value;
}
// classic-ui upper row: auxUp then the panel (server-side) preedit.
inline std::string panel_upper_text(const CandidatePage &page) {
  return page.aux_up + page.panel_preedit;
}

// For display (including the detail box), a label made of decimal digits, one ASCII dot and
// optional trailing ASCII spaces is shown as the digits alone: the engine's real labels end
// in a space ("1. "), and the layout adds the only gap. Empty labels, labels with more than
// one dot, dot-only labels without digits and arbitrary non-index labels stay byte for byte;
// the projection is never mutated.
inline std::string display_index(const std::string &label) {
  std::size_t digits = 0;
  while (digits < label.size() && label[digits] >= '0' && label[digits] <= '9')
    ++digits;
  if (digits == 0 || digits >= label.size() || label[digits] != '.')
    return label;
  std::size_t tail = digits + 1;
  while (tail < label.size() && label[tail] == ' ')
    ++tail;
  if (tail != label.size())
    return label;
  return label.substr(0, digits);
}

// The one "too long" cap shared by every arrangement that lays cells out in a row: a cell
// shows at most this many CJK ideographs of its candidate text plus comment, measured in
// the candidate font with the same `measure` the layout sizes with. The displayed index
// and its gap are added on top of the cap rather than taken out of it, so a labelled cell
// is not narrower than an unlabelled one. Past the cap the cell is ellipsized, `clipped`
// is set, and the detail popup offers the whole string: what the engine commits is never
// shortened, only what is drawn.
inline constexpr int kLongCandidateIdeographs = 8;

// The smaller index font is derived from the user's own candidate font at this one ratio;
// layout metrics, the index font handle and the Settings preview all use it.
inline constexpr int kIndexScalePercent = 80;

// Drawing roles shared by the panel and the full-text box. Body text, the smaller index and
// the engine comment each carry their own colour on both surfaces.
enum class TextRole { Body, Index, Comment };

// Drawn pieces of one slot at their own sizes. All widths are device pixels.
struct LayoutMeasure {
  std::function<int(const std::string &)> text;
  std::function<int(const std::string &)> index;
  int gap = 0; // index gap
  std::function<int(const std::string &)> auxiliary{};
};

struct SlotDisplayRuns {
  std::string index; // dotless index; empty when the label has no display form
  int index_width = 0;
  int gap_width = 0;
  std::string body; // entry.text, drawn in the candidate font
  int body_width = 0;
  std::string comment; // entry.comment, drawn after one space in the candidate font
  int space_width = 0;
  int comment_width = 0;

  int natural() const {
    return index_width + (index.empty() ? 0 : gap_width) + body_width +
           (comment.empty() ? 0 : space_width + comment_width);
  }
  int body_and_comment() const {
    return body_width + (comment.empty() ? 0 : space_width + comment_width);
  }
};

inline SlotDisplayRuns slot_display_runs(const CandidateEntry &entry,
                                         const LayoutMeasure &measure) {
  SlotDisplayRuns runs;
  runs.index = display_index(entry.label);
  if (!runs.index.empty()) {
    runs.index_width = measure.index ? measure.index(runs.index) : 0;
    runs.gap_width = measure.gap;
  }
  runs.body = entry.text;
  runs.body_width = measure.text ? measure.text(runs.body) : 0;
  runs.comment = entry.comment;
  if (!runs.comment.empty()) {
    runs.space_width = measure.text ? measure.text(" ") : 0;
    runs.comment_width = measure.text ? measure.text(runs.comment) : 0;
  }
  return runs;
}

// One fragment of a wrapped detail line, with the font role and its measured width.
struct DetailFragment {
  std::string text;
  TextRole role = TextRole::Body;
  int width = 0;
};

// Decode one UTF-8 code point at `offset`; returns its byte length and writes the code
// point. An invalid byte is treated as one single-byte code point so a corrupt input never
// makes the loop lose a byte or split a valid code point across lines.
inline std::size_t utf8_decode(const std::string &text, std::size_t offset,
                               std::uint32_t &codepoint) {
  const auto byte = [&](std::size_t index) {
    return static_cast<unsigned char>(text[index]);
  };
  const unsigned char lead = byte(offset);
  if (lead < 0x80) {
    codepoint = lead;
    return 1;
  }
  const auto continuation = [&](std::size_t index) {
    return index < text.size() && (byte(index) & 0xC0) == 0x80;
  };
  if ((lead & 0xE0) == 0xC0 && continuation(offset + 1)) {
    codepoint = (static_cast<std::uint32_t>(lead & 0x1F) << 6) | (byte(offset + 1) & 0x3F);
    return 2;
  }
  if ((lead & 0xF0) == 0xE0 && continuation(offset + 1) && continuation(offset + 2)) {
    codepoint = (static_cast<std::uint32_t>(lead & 0x0F) << 12) |
                (static_cast<std::uint32_t>(byte(offset + 1) & 0x3F) << 6) |
                (byte(offset + 2) & 0x3F);
    return 3;
  }
  if ((lead & 0xF8) == 0xF0 && continuation(offset + 1) && continuation(offset + 2) &&
      continuation(offset + 3)) {
    codepoint = (static_cast<std::uint32_t>(lead & 0x07) << 18) |
                (static_cast<std::uint32_t>(byte(offset + 1) & 0x3F) << 12) |
                (static_cast<std::uint32_t>(byte(offset + 2) & 0x3F) << 6) |
                (byte(offset + 3) & 0x3F);
    return 4;
  }
  codepoint = lead;
  return 1;
}

inline size_t detail_cluster(const std::string &s, size_t offset, std::uint32_t &cp) {
  const auto size = utf8_decode(s, offset, cp);
  return emoji::cluster(cp, size, [&](size_t i, unsigned &c) {
    return offset + i < s.size() ? utf8_decode(s, offset + i, c) : 0;
  }).length;
}

// A break may occur between CJK ideographs (including the supplementary planes) and after
// whitespace, never inside a Latin/digit word.
inline bool is_break_after_codepoint(std::uint32_t cp) {
  return (cp >= 0x2E80 && cp <= 0x9FFF) || (cp >= 0xF900 && cp <= 0xFAFF) ||
         (cp >= 0x20000 && cp <= 0x2FFFF);
}

// Wrap the displayed detail runs at `width` using pure break opportunities: a break after
// whitespace and between CJK ideographs, never inside a Latin/digit word. A single piece
// wider than the line is broken at cluster boundaries. Explicit newlines are line breaks.
// Both measurement and painting call this one rule, so the height counted and the text drawn
// cannot differ. Each returned line holds fragments in draw order; an empty input returns no
// lines. A merged fragment accumulates both its text and its width.
inline std::vector<std::vector<DetailFragment>>
wrap_detail_runs(const std::vector<DetailFragment> &runs, int width,
                 const std::function<int(const std::string &, TextRole)> &measure) {
  const int limit = (std::max)(1, width);
  std::vector<std::vector<DetailFragment>> lines;
  std::vector<DetailFragment> line;
  int line_width = 0;
  const auto measure_piece = [&](const std::string &text, TextRole role) {
    return measure ? measure(text, role) : static_cast<int>(text.size()) * 8;
  };
  const auto append = [&](const std::string &text, TextRole role, int w) {
    if (!line.empty() && line.back().role == role) {
      line.back().text += text;
      line.back().width += w;
    } else {
      line.push_back(DetailFragment{text, role, w});
    }
    line_width += w;
  };
  const auto flush = [&] {
    lines.push_back(std::move(line));
    line.clear();
    line_width = 0;
  };
  const auto place_piece = [&](const std::string &text, TextRole role) {
    if (text.empty())
      return;
    const int w = measure_piece(text, role);
    if (!line.empty() && line_width + w > limit)
      flush();
    if (w > limit) {
      // A single word wider than the line breaks at cluster boundaries.
      for (std::size_t offset = 0; offset < text.size();) {
        std::uint32_t cp = 0;
        const std::size_t length = detail_cluster(text, offset, cp);
        const std::string piece = text.substr(offset, length);
        const int cw = measure_piece(piece, role);
        if (!line.empty() && line_width + cw > limit)
          flush();
        append(piece, role, cw);
        offset += length;
      }
      return;
    }
    append(text, role, w);
  };

  for (const auto &run : runs) {
    if (run.text.empty())
      continue;
    const TextRole role = run.role;
    std::string word;
    const auto flush_word = [&] {
      if (word.empty())
        return;
      place_piece(word, role);
      word.clear();
    };
    for (std::size_t offset = 0; offset < run.text.size();) {
      std::uint32_t cp = 0;
      const std::size_t length = detail_cluster(run.text, offset, cp);
      const std::string piece = run.text.substr(offset, length);
      offset += length;
      if (cp == '\r') {
        if (offset < run.text.size() && run.text[offset] == '\n')
          continue; // CRLF is one line break, handled by the following LF
        flush_word();
        flush();
        continue;
      }
      if (cp == '\n') {
        flush_word();
        flush();
        continue;
      }
      const bool whitespace = cp == ' ' || cp == '\t';
      if (whitespace || is_break_after_codepoint(cp)) {
        flush_word();
        place_piece(piece, role);
      } else {
        word += piece;
      }
    }
    flush_word();
  }
  if (!line.empty())
    lines.push_back(std::move(line));
  return lines;
}

// Displayed detail fragments (dotless index, gap, text and comment) in draw order.
inline std::vector<DetailFragment> detail_fragments(const CandidateEntry &entry,
                                                    const LayoutMeasure &measure) {
  const auto runs = slot_display_runs(entry, measure);
  std::vector<DetailFragment> out;
  if (!runs.index.empty()) {
    out.push_back(DetailFragment{runs.index, TextRole::Index, runs.index_width});
    out.push_back(DetailFragment{" ", TextRole::Index, runs.gap_width});
  }
  out.push_back(DetailFragment{runs.body, TextRole::Body, runs.body_width});
  if (!runs.comment.empty()) {
    out.push_back(DetailFragment{" ", TextRole::Comment, runs.space_width});
    out.push_back(DetailFragment{runs.comment, TextRole::Comment, runs.comment_width});
  }
  return out;
}

struct CandidatePanelLayout {
  LayoutRect upper;              // empty when there is no upper-row text
  LayoutRect lower;              // empty when there is no auxDown
  std::vector<LayoutRect> slots; // aligned with page.entries
  // Aligned with page.entries: 1 when the slot's text does not fit its rect and is drawn
  // with an ellipsis. The popup offers the full text for such a slot; the candidate
  // itself is never shortened — what is committed is always the engine's own string.
  std::vector<std::uint8_t> clipped;
  // Actionable, half-open hit targets. Only available pager directions and a compatible
  // tray's gear have a non-empty rect; a disabled icon has paint geometry only.
  LayoutRect prev;
  LayoutRect next;
  LayoutRect gear;
  // Paint geometry of the two chevrons (non-empty even when disabled) and the separator
  // before the gear (absent without a compatible tray). None of these is actionable.
  LayoutRect prev_paint;
  LayoutRect next_paint;
  LayoutRect separator;
  int width = 0;
  int height = 0;
  bool slot_clipped(std::size_t index) const {
    return index < clipped.size() && clipped[index] != 0;
  }
  // Vertical only: how many candidate rows this page has, how many of them the popup shows,
  // and which one is the first shown. A column that fits leaves first_row 0 and
  // visible_rows == total_rows. The rows outside the window keep their index and get an
  // empty rect (no draw, no hit), so what the pointer can hit is exactly what is on screen.
  int first_row = 0;
  int visible_rows = 0;
  int total_rows = 0;
  // How many complete rows of this arrangement the work area can hold at the font and DPI the
  // panel was laid out with (at most five). The host groups scroll pages by this number, so
  // what the paging keys call a page and what the popup shows are the same thing; 0 means the
  // layout had no ceiling to apply (an unbounded test layout).
  int row_capacity = 0;
  // The padding inside every slot, on the left and on the right, that the layout already
  // reserved when it sized the slot. The painter subtracts exactly this to get the rectangle
  // it draws into, so the width the text was measured at and the width it is drawn in are the
  // same number — the painting side must not add an inset of its own.
  int text_inset = 0;
  // The rectangle a slot's text is drawn into: the slot minus `text_inset` on both sides, never
  // narrower than one pixel. One definition, used by the painter and by `clipped` above.
  LayoutRect text_rect(std::size_t index) const {
    if (index >= slots.size())
      return LayoutRect{};
    const LayoutRect &slot = slots[index];
    if (slot.empty())
      return LayoutRect{};
    const int left = slot.left + text_inset;
    const int right = slot.right - text_inset;
    return LayoutRect{left, slot.top, (std::max)(left + 1, right), slot.bottom};
  }
  bool rows_hidden_above() const { return first_row > 0; }
  bool rows_hidden_below() const { return first_row + visible_rows < total_rows; }
};

// Device-pixel metrics. The values that are not typographic (margins, gaps, arrows) keep
// the proportions they had at 96 dpi, scaled by the target DPI in one place instead of
// being multiplied a second time somewhere else.
struct LayoutMetrics {
  int line_height = 20; // measured text height of the popup font, device pixels
  int item_padding = 3; // vertical padding inside a slot, above and below the text
  int row_height = 0;   // line_height + 2 * item_padding; computed when left 0
  // Horizontal padding inside a slot, on each side. A slot is sized as
  // `text + 2 * item_inset`, and the text is drawn into exactly `slot - 2 * item_inset`, so a
  // candidate that fits its own measurement is never ellipsized for want of two pixels. Zero
  // would be consistent but leaves the text touching the highlight rectangle's edge.
  int item_inset = 2;
  int side_margin = 6;
  int item_gap = 12;
  int pager_width = 20;
  int min_vertical_width = 180;
  int min_width = 40;
  // R75 appearance and control metrics, all derived once from DPI in layout_metrics_for.
  // The smaller index font is a ratio of the user's own font; the user's text is never
  // shrunk, and the border/inner padding fit inside the existing side_margin allowance.
  // DWM CP_ROUND uses 8 DIP, so the drawn outline uses the same scaled radius.
  int corner_radius = 8;
  int selection_radius = 4;
  int selection_inset = 2;
  int panel_padding = 4;
  int separator_inset = 5;
  int border = 1;
  int icon_gap = 4;
  int separator_width = 1;
  int hidden_bar = 2;
  bool allow_settings = false; // set by the view from live tray availability
};

// Metrics for a font whose drawn text height is `line_height` device pixels on a display
// at `dpi`. 96 dpi reproduces the proportions the popup shipped with.
inline LayoutMetrics layout_metrics_for(int line_height, int dpi) {
  const auto scaled = [dpi](int value) { return value * dpi / 96; };
  LayoutMetrics metrics;
  metrics.line_height = (std::max)(1, line_height);
  metrics.item_padding = (std::max)(2, scaled(3));
  metrics.row_height = metrics.line_height + 2 * metrics.item_padding;
  metrics.item_inset = (std::max)(2, scaled(2));
  metrics.side_margin = (std::max)(3, scaled(6));
  metrics.item_gap = (std::max)(4, scaled(12));
  metrics.pager_width = (std::max)(12, scaled(20));
  metrics.min_vertical_width = (std::max)(60, scaled(180));
  metrics.min_width = (std::max)(24, scaled(40));
  metrics.corner_radius = (std::max)(4, scaled(8));
  metrics.selection_radius = (std::max)(2, scaled(4));
  metrics.selection_inset = (std::max)(1, scaled(2));
  metrics.panel_padding = (std::max)(1, scaled(4));
  metrics.separator_inset = (std::max)(1, scaled(5));
  metrics.border = (std::max)(1, scaled(1));
  metrics.icon_gap = (std::max)(2, scaled(4));
  metrics.separator_width = (std::max)(1, scaled(1));
  metrics.hidden_bar = (std::max)(1, scaled(2));
  return metrics;
}

// Width of the whole right-aligned control group, including both dimmed chevrons and, when
// a compatible tray is available, the separator and the gear.
inline int control_group_width(const LayoutMetrics &metrics) {
  const int icons = 2 * metrics.pager_width;
  return metrics.allow_settings
             ? icons + 2 * metrics.icon_gap + metrics.separator_width + metrics.pager_width
             : icons;
}

// Place the control group right-aligned in `band` (a horizontal strip from `right` inward),
// leaving gaps and the separator without any action.
inline void place_control_group(const LayoutMetrics &metrics, int right, const LayoutRect &band,
                                bool has_prev, bool has_next, LayoutRect &prev, LayoutRect &next,
                                LayoutRect &prev_paint, LayoutRect &next_paint,
                                LayoutRect &separator, LayoutRect &gear) {
  const int width = metrics.pager_width;
  int cursor = right;
  if (metrics.allow_settings) {
    cursor -= width;
    gear = LayoutRect{cursor, band.top, cursor + width, band.bottom};
    cursor -= metrics.icon_gap + metrics.separator_width;
    // Inset the separator from the top and bottom of its row or band, and reduce the inset
    // when the band itself is shorter than two full insets plus a visible separator.
    const int band_height = (std::max)(0, band.bottom - band.top);
    const int separator_inset =
        (std::min)((std::max)(0, metrics.separator_inset),
                   (std::max)(0, (band_height - 1) / 2));
    separator = LayoutRect{cursor, band.top + separator_inset, cursor + metrics.separator_width,
                           band.bottom - separator_inset};
    cursor -= metrics.icon_gap;
  }
  cursor -= width;
  next_paint = LayoutRect{cursor, band.top, cursor + width, band.bottom};
  if (has_next)
    next = next_paint;
  cursor -= width;
  prev_paint = LayoutRect{cursor, band.top, cursor + width, band.bottom};
  if (has_prev)
    prev = prev_paint;
}

// Bounds the popup must respect. All are device pixels and 0 means "unbounded", so a
// caller with no screen to fit into (a geometry test) gets the plain intrinsic layout.
//
// They are budgets, not hints: the layout below divides the available space before it
// places anything, so the panel's own width and height come out inside these numbers
// rather than being clamped afterwards (clamping a window never made its contents fit).
struct LayoutLimits {
  int max_width = 0;      // the target monitor's work area width
  int max_height = 0;     // and its height
  int max_slot_width = 0; // an upper bound for one slot, independent of the row
};

inline CandidatePanelLayout
layout_candidate_panel(const CandidatePage &page, const LayoutMeasure &measure,
                       const LayoutMetrics &metrics, const LayoutLimits &limits);

inline CandidatePanelLayout
layout_candidate_panel(const CandidatePage &page,
                       const std::function<int(const std::string &)> &measure,
                       const LayoutMetrics &metrics = {}, const LayoutLimits &limits = {}) {
  const LayoutMeasure single{measure, measure, measure ? measure(" ") : 0};
  return layout_candidate_panel(page, single, metrics, limits);
}

// `measure` returns the drawn pixel width of a UTF-8 string in the candidate font, and
// `measure.index` in the smaller index font; `measure.gap` is the drawn index/body space.
inline CandidatePanelLayout
layout_candidate_panel(const CandidatePage &page, const LayoutMeasure &measure,
                       const LayoutMetrics &metrics = {}, const LayoutLimits &limits = {}) {
  CandidatePanelLayout out;
  out.slots.assign(page.entries.size(), LayoutRect{});
  out.clipped.assign(page.entries.size(), 0);
  const int line_height = (std::max)(1, metrics.line_height);
  const int padding = (std::max)(0, metrics.item_padding);
  const int row_height =
      metrics.row_height > 0 ? metrics.row_height : line_height + 2 * padding;
  const int side_margin = (std::max)(0, metrics.side_margin);
  const int item_gap = (std::max)(0, metrics.item_gap);
  const int pager_width = (std::max)(0, metrics.pager_width);
  // The text inside a slot never touches its edge, and the space that costs is reserved once
  // here, so measuring, sizing and clipping all describe the same rectangle.
  const int inset = (std::max)(1, metrics.item_inset);
  out.text_inset = inset;
  const bool bounded_width = limits.max_width > 0;
  const bool bounded_height = limits.max_height > 0;
  const int group_width = control_group_width(metrics);
  const int icon_gap = (std::max)(0, metrics.icon_gap);

  // One content column: the panel never draws wider than the budget, and an auxiliary row
  // is ellipsized inside it like a slot is. Nothing here can be wider than the screen, so
  // there is no state in which a long preedit or prompt pushes the panel off the display.
  const std::string upper = panel_upper_text(page);
  const int aux_rows = (upper.empty() ? 0 : 1) + (page.aux_down.empty() ? 0 : 1);
  bool any_slot = false;
  for (const auto &entry : page.entries)
    any_slot = any_slot || !entry.placeholder;
  const bool pager = page.has_prev || page.has_next;
  // Ordinary horizontal panels use the page arrangement; the scrolling grid adds no outer
  // padding of its own.
  const bool ordinary_horizontal =
      page.layout == CandidateLayout::Horizontal && page.arrangement == CandidateArrangement::Page;
  // Ordinary horizontal panels get one outer padding band above the first row (auxiliary
  // rows included) and below the last one, so the selection block never reaches the panel
  // outline. Vertical and automatic scrolling add no height; the band is dropped first when
  // the work area is too short.
  int panel_pad = ordinary_horizontal ? (std::max)(0, metrics.panel_padding) : 0;
  const bool has_candidate_row = any_slot || pager;
  if (panel_pad > 0) {
    if (aux_rows == 0 && !has_candidate_row) {
      panel_pad = 0;
    } else if (bounded_height) {
      const int base = aux_rows * row_height + (has_candidate_row ? row_height : 0);
      if (base + 2 * panel_pad > limits.max_height)
        panel_pad = 0;
    }
  }
  int top = panel_pad;
  int width = (std::max)(1, metrics.min_width);
  const auto place_text_row = [&](const std::string &text, LayoutRect &rect) {
    const auto &plain = measure.auxiliary ? measure.auxiliary : measure.text;
    const int natural = (plain ? plain(text) : 0) + side_margin;
    int right = side_margin + natural;
    if (bounded_width)
      right = (std::min)(right, (std::max)(side_margin + 1, limits.max_width - side_margin));
    rect = LayoutRect{side_margin, top, right, top + row_height};
    width = (std::max)(width, right + side_margin);
    top += row_height;
  };
  if (!upper.empty())
    place_text_row(upper, out.upper);
  if (!page.aux_down.empty())
    place_text_row(page.aux_down, out.lower);

  if (!any_slot && !pager) {
    // Auxiliary-only panels stay visible and non-selectable, without candidate controls.
    out.width = width;
    out.height = top + panel_pad;
    return out;
  }

  std::size_t count = 0;
  for (const auto &entry : page.entries)
    if (!entry.placeholder)
      ++count;

  // The cap is measured once per page, in the font the layout is laying out with. `budget`
  // is the work area's share for one cell (0 when there is no budget to apply); the smaller
  // of the two caps wins, so the panel is still inside the screen when the share is tighter
  // than eight ideographs. The cap covers body plus comment; the index and gap are outside.
  std::string ideographs;
  ideographs.reserve(static_cast<std::size_t>(kLongCandidateIdeographs) * 3);
  for (int index = 0; index < kLongCandidateIdeographs; ++index)
    ideographs += "中";
  const int long_text_cap = measure.text ? measure.text(ideographs) : 0;
  const auto runs_for = [&](const CandidateEntry &entry) {
    return slot_display_runs(entry, measure);
  };
  // `budget` is the whole slot width, including both insets. The eight-ideograph cap keeps
  // the index and gap outside it; the insets are reserved in both caps.
  const auto slot_limit = [&](const SlotDisplayRuns &runs, int budget) {
    int limit = long_text_cap + runs.index_width + (runs.index.empty() ? 0 : runs.gap_width) +
                2 * inset;
    if (budget > 0)
      limit = (std::min)(limit, budget);
    return (std::max)(2 * inset + 1, limit);
  };

  // The automatic scrolling arrangement: a grid whose columns are the engine's own page
  // size and whose rows are the engine's own pages. `entries` already is a contiguous run of
  // engine pages (see CandidateScrollWindow), so placement is pure index arithmetic over the
  // engine's order — no re-sorting, no renumbering, and a cell's position in entries is the
  // only identity the hit test needs.
  if (page.arrangement == CandidateArrangement::Scroll && page.page_size > 0 &&
      !page.entries.empty()) {
    const int columns =
        (std::max)(1, (std::min)(page.page_size, static_cast<int>(page.entries.size())));
    const int rows = (static_cast<int>(page.entries.size()) + columns - 1) / columns;
    int band = pager ? row_height : 0;
    // The existing upper control band shrinks only when keeping its full height would push
    // even one complete candidate row past the work area. Both text rows, one candidate row
    // and the capacity budget are preserved; the band takes the remaining space.
    if (pager && bounded_height && top + band + row_height + side_margin > limits.max_height)
      band = (std::clamp)(limits.max_height - top - side_margin - row_height, 0, row_height);
    const bool inline_controls = !pager && group_width > 0;

    // One width per column, not one for the whole grid: a column is as wide as the widest
    // cell it holds, so a page with one long candidate beside single characters does not
    // draw four empty blocks. The widest cell of a column is taken over every row of the
    // scroll window — all of `entries`, not only the rows on screen — so the grid keeps its
    // shape while the highlight walks from row to row. Columns still line up because a cell
    // is placed at its own column's left edge; index arithmetic, hit testing and the
    // row/column navigation are unchanged.
    std::vector<SlotDisplayRuns> runs(page.entries.size());
    std::vector<int> natural(page.entries.size(), 0);
    std::vector<int> cell_width(page.entries.size(), 0);
    std::vector<int> column_width(static_cast<std::size_t>(columns), 0);
    int share = 0; // the work area's share for one column; 0 = no budget to apply
    if (bounded_width) {
      const int content = limits.max_width - 2 * side_margin - (columns - 1) * item_gap -
                          (inline_controls ? group_width + icon_gap : 0);
      share = content > 0 ? content / columns : 1;
    }
    if (limits.max_slot_width > 0)
      share = share > 0 ? (std::min)(share, limits.max_slot_width) : limits.max_slot_width;
    for (std::size_t index = 0; index < page.entries.size(); ++index) {
      if (page.entries[index].placeholder)
        continue;
      runs[index] = runs_for(page.entries[index]);
      natural[index] = runs[index].natural() + 2 * inset;
      // This cell's own limit: the cap plus its own index, and no more than the budget. The
      // column takes the widest of these; the cell keeps its own, left-aligned in the column.
      cell_width[index] = (std::min)(natural[index], slot_limit(runs[index], share));
      int &column = column_width[index % static_cast<std::size_t>(columns)];
      column = (std::max)(column, cell_width[index]);
    }
    for (auto &column : column_width)
      column = (std::max)(1, column);

    // Column left edges from the widths above: column c starts one gap after column c-1 ends.
    std::vector<int> column_left(static_cast<std::size_t>(columns), side_margin);
    for (int column = 1; column < columns; ++column)
      column_left[static_cast<std::size_t>(column)] =
          column_left[static_cast<std::size_t>(column - 1)] +
          column_width[static_cast<std::size_t>(column - 1)] + item_gap;

    int panel_width = column_left[static_cast<std::size_t>(columns - 1)] +
                      column_width[static_cast<std::size_t>(columns - 1)] + side_margin;
    if (inline_controls)
      // Reserve the inline group's width beside the first row instead of taking it out of
      // the cells: only a real work-area budget may shrink a cell.
      panel_width = (std::max)(panel_width, column_left[static_cast<std::size_t>(columns - 1)] +
                                                column_width[static_cast<std::size_t>(columns - 1)] +
                                                icon_gap + group_width + side_margin);
    if (pager || metrics.allow_settings)
      panel_width = (std::max)(panel_width, 2 * side_margin + group_width);
    if (bounded_width)
      panel_width = (std::min)(panel_width, (std::max)(limits.max_width, metrics.min_width));
    width = (std::max)(width, panel_width);

    out.total_rows = rows;
    // Five rows is the window's own size; a work area that cannot hold them shows fewer,
    // anchored so the row the paging keys are on stays visible. The font is never shrunk to
    // make more fit, and a row outside the window keeps its index with an empty rect.
    // The capacity is what the panel can hold, measured with the same numbers it places rows
    // with — the text rows above it and the pager band included, so a host that groups by
    // this number never asks for a row that would not fit.
    constexpr int max_scroll_rows = 5;
    int capacity = max_scroll_rows;
    if (bounded_height) {
      const int available = limits.max_height - top - band - side_margin;
      capacity = (std::clamp)(available / (std::max)(1, row_height), 1, max_scroll_rows);
    }
    out.row_capacity = capacity;
    int visible = (std::min)(rows, capacity);
    int first = 0;
    if (visible < rows) {
      const int anchor = (std::min)(page.current_row(), rows - 1);
      first = (std::clamp)(anchor - (visible - 1), 0, rows - visible);
    }
    out.first_row = first;
    out.visible_rows = visible;

    // With neither pager direction, the control group sits beside the first visible row
    // with its width reserved. Under width pressure decorative gaps shrink first and cell
    // rectangles yield; targets stay disjoint and no extra row is charged.
    const int inline_right = width - side_margin - group_width;
    const int inline_gap =
        (std::min)(icon_gap, (std::max)(0, inline_right - side_margin - 2 * inset));
    for (std::size_t index = 0; index < page.entries.size(); ++index) {
      if (page.entries[index].placeholder)
        continue; // keeps its cell, draws nothing
      const std::size_t column = index % static_cast<std::size_t>(columns);
      const int row = static_cast<int>(index) / columns;
      const int shown = row - first;
      if (shown < 0 || shown >= visible)
        continue;
      int left = column_left[column];
      const int y = top + band + shown * row_height;
      int right = left + cell_width[index];
      if (inline_controls && shown == 0) {
        const int ceiling = inline_right - inline_gap;
        if (right > ceiling)
          right = (std::max)(left + 1, ceiling);
      }
      out.slots[index] = LayoutRect{left, y, right, y + row_height};
      out.clipped[index] = natural[index] > right - left ? 1 : 0;
    }
    const int band_top = top;
    const int band_bottom = top + band;
    if (pager) {
      place_control_group(metrics, width - side_margin, LayoutRect{0, band_top, 0, band_bottom},
                          page.has_prev, page.has_next, out.prev, out.next, out.prev_paint,
                          out.next_paint, out.separator, out.gear);
    }
    if (inline_controls) {
      // The first visible row is drawn at top + band regardless of first_row; the controls
      // sit beside that row, never beside a hidden one.
      const int first_y = top + band;
      place_control_group(metrics, width - side_margin,
                          LayoutRect{0, first_y, 0, first_y + row_height}, page.has_prev,
                          page.has_next, out.prev, out.next, out.prev_paint, out.next_paint,
                          out.separator, out.gear);
    }
    top = top + band + visible * row_height + side_margin;
    out.width = width;
    out.height = top;
    return out;
  }

  if (page.layout == CandidateLayout::Horizontal) {
    // One row, in page order, followed by the right-aligned control group. Both icons and
    // any gear are budgeted before the remaining width is shared among the cells. Under a
    // tight width the decorative inter-cell gaps yield first so the cells and the control
    // group stay disjoint inside the work area even with many long candidates.
    const int cell_count = static_cast<int>(count);
    int horizontal_gap = item_gap;
    if (bounded_width && cell_count > 1) {
      const int minimum = 2 * side_margin + cell_count * (2 * inset + 1) + icon_gap +
                          group_width;
      if (minimum + (cell_count - 1) * horizontal_gap > limits.max_width) {
        const int spare = limits.max_width - minimum;
        horizontal_gap = (std::max)(0, spare / (cell_count - 1));
      }
    }
    const int control_reserve = group_width + (count > 0 ? icon_gap : 0);
    const int gaps = cell_count > 1 ? (cell_count - 1) * horizontal_gap : 0;
    int cap = limits.max_slot_width;
    if (bounded_width && count > 0) {
      const int content =
          limits.max_width - 2 * side_margin - control_reserve - gaps;
      const int per = content > 0 ? content / static_cast<int>(count) : 1;
      cap = cap > 0 ? (std::min)(cap, per) : per;
      cap = (std::max)(cap, 1);
    }

    int x = side_margin;
    int remaining = static_cast<int>(count);
    for (std::size_t index = 0; index < page.entries.size(); ++index) {
      if (page.entries[index].placeholder)
        continue; // index kept, no displayed slot
      const auto runs = runs_for(page.entries[index]);
      const int natural = runs.natural() + 2 * inset;
      const int w = (std::min)(natural, slot_limit(runs, cap));
      out.slots[index] = LayoutRect{x, top, x + w, top + row_height};
      out.clipped[index] = natural > w ? 1 : 0;
      --remaining;
      x += w;
      if (remaining > 0)
        x += horizontal_gap;
    }
    const int control_left =
        (std::max)(x + (count > 0 ? icon_gap : 0), width - side_margin - group_width);
    width = (std::max)(width, control_left + group_width + side_margin);
    if (bounded_width)
      width = (std::min)(width, (std::max)(limits.max_width, metrics.min_width));
    place_control_group(metrics, width - side_margin,
                        LayoutRect{0, top, 0, top + row_height}, page.has_prev, page.has_next,
                        out.prev, out.next, out.prev_paint, out.next_paint, out.separator,
                        out.gear);
    top += row_height + panel_pad;
  } else {
    // One column, in page order — always one column. A column taller than the space it is
    // given is shown through a bounded viewport that keeps the highlighted candidate in
    // view, rather than continuing sideways: a second column would change the reading order
    // the engine's own PageSize defines (down the list, one page at a time), and the
    // product does not redefine that. The user's font is never shrunk and no candidate is
    // dropped; a row outside the window keeps its index with an empty rect.
    // Only an existing pager band may be used for the control group; with neither paging
    // direction the group goes inline beside the first visible row and never adds a row.
    int band = pager ? row_height : 0;
    // The existing upper control band shrinks only when its full height would push the one
    // complete candidate row past the work area. Both text rows, that row and the original
    // capacity ceiling keep their values.
    if (pager && bounded_height && top + band + row_height + side_margin > limits.max_height)
      band = (std::clamp)(limits.max_height - top - side_margin - row_height, 0, row_height);
    const bool inline_controls = !pager && group_width > 0;

    const int rows = static_cast<int>(count);
    out.total_rows = rows;
    // How many whole rows the budget can show. At least one: a window that cannot show a
    // single candidate would have nothing to scroll and no way to reach any of them.
    int visible = rows;
    if (bounded_height && rows > 1) {
      const int available = limits.max_height - top - band - side_margin;
      const int fits = available / row_height;
      if (fits < rows)
        visible = (std::max)(1, fits);
    }
    // The window keeps the highlighted row visible, and it keeps the rows that precede it
    // as context: the highlighted row sits at the bottom of the window once the list is
    // longer than the window, which is the arrangement the paging keys move one row at a
    // time. With nothing highlighted the window starts at the first row.
    int first = 0;
    if (visible < rows) {
      int anchor = 0;
      for (std::size_t index = 0;
           index < page.entries.size() && static_cast<std::int32_t>(index) < page.cursor_index;
           ++index)
        if (!page.entries[index].placeholder)
          ++anchor;
      first = (std::clamp)(anchor - (visible - 1), 0, rows - visible);
    }
    out.first_row = first;
    out.visible_rows = visible;

    int column_width = (std::max)(1, metrics.min_vertical_width);
    for (const auto &entry : page.entries)
      if (!entry.placeholder)
        column_width = (std::max)(column_width, runs_for(entry).natural() + 2 * side_margin +
                                                    pager_width);
    if (inline_controls) {
      // With no pager band the group sits beside the first *visible* row: reserve that row's
      // full natural slot width, the gap and the whole group, so only a real work-area
      // limit can clip it.
      const CandidateEntry *first_visible = nullptr;
      int seen = 0;
      for (const auto &entry : page.entries) {
        if (entry.placeholder)
          continue;
        if (seen == first) {
          first_visible = &entry;
          break;
        }
        ++seen;
      }
      if (first_visible != nullptr) {
        const int first_width = runs_for(*first_visible).natural() + 2 * inset;
        column_width = (std::max)(column_width,
                                  first_width + 2 * side_margin + icon_gap + group_width);
      } else {
        column_width = (std::max)(column_width, group_width + 2 * side_margin + 2 * inset);
      }
    }
    if (bounded_width)
      column_width = (std::min)(column_width, (std::max)(limits.max_width, metrics.min_width));
    width = (std::max)(width, column_width);
    if (bounded_width)
      width = (std::min)(width, (std::max)(limits.max_width, metrics.min_width));

    const int inline_right = width - side_margin - group_width;
    const int inline_gap =
        (std::min)(icon_gap, (std::max)(0, inline_right - side_margin - 2 * inset));
    int row = 0;
    for (std::size_t index = 0; index < page.entries.size(); ++index) {
      if (page.entries[index].placeholder)
        continue;
      const int shown = row - first;
      if (shown >= 0 && shown < visible) {
        const int left = side_margin;
        int right = width - side_margin;
        if (inline_controls && shown == 0)
          right = (std::max)(left + 1, inline_right - inline_gap);
        const int y = top + band + shown * row_height;
        out.slots[index] = LayoutRect{left, y, (std::max)(left + 1, right), y + row_height};
        // The same rectangle the painter uses: the slot minus its inset on both sides.
        const int text_width = (std::max)(left + 1, right) - left - 2 * inset;
        out.clipped[index] =
            runs_for(page.entries[index]).natural() > text_width ? 1 : 0;
      }
      ++row;
    }
    if (pager) {
      place_control_group(metrics, width - side_margin,
                          LayoutRect{0, top, 0, top + band}, page.has_prev, page.has_next,
                          out.prev, out.next, out.prev_paint, out.next_paint, out.separator,
                          out.gear);
    }
    if (inline_controls) {
      // The first visible row is drawn at top + band regardless of first_row; the controls
      // sit beside that row, never beside a hidden one.
      const int first_y = top + band;
      place_control_group(metrics, width - side_margin,
                          LayoutRect{0, first_y, 0, first_y + row_height}, page.has_prev,
                          page.has_next, out.prev, out.next, out.prev_paint, out.next_paint,
                          out.separator, out.gear);
    }
    top = top + band + visible * row_height + side_margin;
  }
  out.width = width;
  out.height = top;
  return out;
}

// Pointer hit on the laid-out panel: the gear, a pager arrow, or the page-local index of
// the displayed slot under the point. Panel text rows, gaps and separators are not actionable.
struct PanelHit {
  enum class Kind { Select, PageNext, PagePrev, Settings } kind = Kind::Select;
  std::int32_t index = -1;
};
inline std::optional<PanelHit> hit_test_candidate_panel(const CandidatePanelLayout &layout, int x,
                                                        int y) {
  if (layout.gear.contains(x, y))
    return PanelHit{PanelHit::Kind::Settings, -1};
  if (layout.prev.contains(x, y))
    return PanelHit{PanelHit::Kind::PagePrev, -1};
  if (layout.next.contains(x, y))
    return PanelHit{PanelHit::Kind::PageNext, -1};
  for (std::size_t slot = 0; slot < layout.slots.size(); ++slot)
    if (layout.slots[slot].contains(x, y))
      return PanelHit{PanelHit::Kind::Select, static_cast<std::int32_t>(slot)};
  return std::nullopt;
}

// Where the full-text popup goes, in screen coordinates. Two invariants, both absolute:
// the returned rect stays inside `work`, and it never overlaps `panel`. A popup that sat on
// the candidate list would eat the click the user aimed at a candidate, and once the text
// is long enough to scroll the popup also takes the pointer (it can no longer be
// click-through), so an overlap would trap it over the very list it is describing.
//
// `width`/`height` are the size the text wanted; `gap` separates the popup from the panel.
// Preference order is the reader's: directly below, then directly above, then beside on the
// side that has room. When none of those bands can hold the *full* height, the popup is
// bound to the largest non-overlapping band — the leftover text scrolls, exactly as when it
// was bounded by the whole work area, rather than spilling over the panel or off the screen.
// The returned rect is empty when the work area is degenerate or when the panel leaves no
// free band at all; an empty result means "show nothing", never "show it over the panel".
inline LayoutRect place_fulltext_tip(const LayoutRect &panel, const LayoutRect &work, int width,
                                     int height, int gap) {
  const int l = (std::max)(0, width);
  const int h = (std::max)(0, height);
  const int g = (std::max)(0, gap);
  if (work.right <= work.left || work.bottom <= work.top)
    return LayoutRect{};

  // The four regions the panel leaves free, already clipped to the work area. Each is by
  // construction disjoint from the panel (they start or end a `gap` clear of it).
  const LayoutRect below{work.left, (std::min)(work.bottom, panel.bottom + g), work.right,
                         work.bottom};
  const LayoutRect above{work.left, work.top, work.right, (std::max)(work.top, panel.top - g)};
  const LayoutRect right{
      (std::min)(work.right, panel.right + g), work.top, work.right, work.bottom};
  const LayoutRect left_band{work.left, work.top, (std::max)(work.left, panel.left - g),
                             work.bottom};

  // A band holds the popup whole only if it is at least as large in both dimensions.
  const auto holds = [&](const LayoutRect &band) {
    return !band.empty() && band.right - band.left >= l && band.bottom - band.top >= h;
  };
  // x chosen so [x, x+l] stays inside work, preferring to start under the panel's left edge.
  const auto clamp_x = [&](int preferred) {
    return (std::clamp)(preferred, work.left, (std::max)(work.left, work.right - l));
  };
  // y chosen so [y, y+h] stays inside work, preferring to hug the panel.
  const auto clamp_y = [&](int preferred) {
    return (std::clamp)(preferred, work.top, (std::max)(work.top, work.bottom - h));
  };
  const auto rect = [&](int x, int y) { return LayoutRect{x, y, x + l, y + h}; };

  if (holds(below))
    return rect(clamp_x(panel.left), below.top);
  if (holds(above))
    return rect(clamp_x(panel.left), above.bottom - h);
  if (holds(right))
    return rect(right.left, clamp_y(panel.top));
  if (holds(left_band))
    return rect(left_band.right - l, clamp_y(panel.top));

  // Nothing fits the full text: bind the popup to the largest non-overlapping band and let
  // the rest scroll. Its size is capped to the band, so it cannot reach past the work area
  // or back over the panel.
  auto widest = [](const LayoutRect &b) { return (b.right - b.left) * (b.bottom - b.top); };
  const LayoutRect *best = &below;
  for (const LayoutRect *band : {&below, &above, &right, &left_band})
    if (!band->empty() && widest(*band) > widest(*best))
      best = band;
  if (best->empty()) {
    // The panel leaves no region at all (it fills the work area). There is then no honest
    // place for the text: an empty rect means "do not show it", which the caller turns into
    // a hidden box. Covering the candidates instead would swallow the click aimed at one of
    // them, which is exactly what this function exists to prevent.
    return LayoutRect{};
  }
  const int ew = (std::min)(l, best->right - best->left);
  const int eh = (std::min)(h, best->bottom - best->top);
  const int x = (std::clamp)(panel.left, best->left, (std::max)(best->left, best->right - ew));
  const int y = (std::clamp)(panel.top, best->top, (std::max)(best->top, best->bottom - eh));
  return LayoutRect{x, y, x + ew, y + eh};
}

} // namespace fusion::tsf
