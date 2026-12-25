#include "tsf/candidate_view.hpp"

#include "tsf/candidate_view_internal.hpp"

#include <windows.h>

#include <algorithm>
#include <string>

namespace fusion::tsf {
namespace detail = candidate_view_detail;

void CandidateView::draw(HDC dc) {
  RECT bounds{};
  GetClientRect(hwnd_, &bounds);
  FillRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
  SetBkMode(dc, TRANSPARENT);
  HGDIOBJ previous_font = SelectObject(dc, font_for(page_.font, dpi_));

  auto draw_text = [&](const LayoutRect &rect, const std::string &utf8, COLORREF color,
                       UINT format) {
    if (rect.empty() || utf8.empty())
      return;
    SetTextColor(dc, color);
    RECT cell = detail::to_rect(rect);
    DrawTextW(dc, detail::to_wide(utf8).c_str(), -1, &cell, format | DT_VCENTER | DT_SINGLELINE);
  };
  // Panel text rows (classic-ui upper: auxUp + panel preedit; lower: auxDown).
  draw_text(layout_.upper, panel_upper_text(page_), RGB(0, 0, 0), DT_LEFT | DT_END_ELLIPSIS);
  draw_text(layout_.lower, page_.aux_down, RGB(0, 0, 0), DT_LEFT | DT_END_ELLIPSIS);
  draw_text(layout_.prev, "<", page_.has_prev ? RGB(20, 20, 20) : RGB(160, 160, 160), DT_CENTER);
  draw_text(layout_.next, ">", page_.has_next ? RGB(20, 20, 20) : RGB(160, 160, 160), DT_CENTER);

  for (std::size_t index = 0; index < page_.entries.size() && index < layout_.slots.size();
       ++index) {
    const LayoutRect &slot = layout_.slots[index];
    if (slot.empty())
      continue; // placeholder: index preserved, nothing drawn
    const CandidateEntry &entry = page_.entries[index];
    const bool selected = static_cast<std::int32_t>(index) == page_.cursor_index;
    RECT fill = detail::to_rect(slot);
    if (selected)
      FillRect(dc, &fill, GetSysColorBrush(COLOR_HIGHLIGHT));
    // "label text", then the engine comment after one space in a secondary color. Both
    // halves are single-line and end-ellipsized, but only inside the rectangle the layout
    // measured the text at — the layout already reserved the inset, so nothing is taken off
    // here. A candidate that fits its own measurement is therefore drawn whole: the ellipsis
    // means the text is really wider than the slot, which is exactly what `clipped` says and
    // exactly when the full text is offered beside the panel.
    const std::wstring main = detail::to_wide(slot_main_text(entry));
    RECT cell = detail::to_rect(layout_.text_rect(index));
    const int available = cell.right - cell.left;
    SetTextColor(dc, selected ? RGB(255, 255, 255) : RGB(0, 0, 0));
    DrawTextW(dc, main.c_str(), -1, &cell, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (!entry.comment.empty()) {
      SIZE main_extent{};
      GetTextExtentPoint32W(dc, main.c_str(), static_cast<int>(main.size()), &main_extent);
      // A comment is drawn only beside a main text that was drawn whole: once the main text
      // itself is ellipsized, there is no honest place to put it, and the full-text box
      // already carries both.
      if (main_extent.cx > 0 && main_extent.cx <= available) {
        const std::wstring separator = main + L" ";
        SIZE offset{};
        GetTextExtentPoint32W(dc, separator.c_str(), static_cast<int>(separator.size()), &offset);
        RECT comment_cell = cell;
        comment_cell.left = detail::to_rect(layout_.text_rect(index)).left + offset.cx;
        if (comment_cell.left < comment_cell.right) {
          SetTextColor(dc, selected ? RGB(255, 255, 255) : RGB(110, 110, 110));
          DrawTextW(dc, detail::to_wide(entry.comment).c_str(), -1, &comment_cell,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
      }
    }
  }
  // A vertical column longer than the space it was given shows a window of its rows. A thin
  // bar inside the candidate area's own edge padding says which way the rest of the page
  // continues, so a hidden row is visibly hidden rather than silently missing; the bar is
  // decoration only and takes no pointer.
  if (layout_.total_rows > layout_.visible_rows) {
    const int bar = (std::max)(1, detail::scaled(2, dpi_));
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
      const HBRUSH shade = GetSysColorBrush(COLOR_BTNSHADOW);
      if (layout_.rows_hidden_above()) {
        RECT more{first->left, first->top, first->right, first->top + bar};
        if (more.bottom > more.top)
          FillRect(dc, &more, shade);
      }
      if (layout_.rows_hidden_below()) {
        RECT more{last->left, last->bottom - bar, last->right, last->bottom};
        if (more.bottom > more.top)
          FillRect(dc, &more, shade);
      }
    }
  }

  if (previous_font != nullptr)
    SelectObject(dc, previous_font);
}
} // namespace fusion::tsf
