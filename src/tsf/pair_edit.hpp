#pragma once

#include "tsf/com_ptr.hpp"
#include <msctf.h>
#include <optional>
#include <string_view>

namespace fusion::tsf::pair_edit {

inline ComRef<ITfRange> selection(ITfContext *context, TfEditCookie ec) {
  TF_SELECTION value{};
  ULONG fetched = 0;
  const HRESULT result = context->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &value, &fetched);
  ComRef<ITfRange> range(value.range);
  if (result != S_OK || fetched != 1 || value.style.fInterimChar)
    return {};
  return range;
}

enum class Next { Match, Different, Unknown };

// Read a clone, never expand the application's selection in place. Some text
// stores return no characters for both end-of-document and unavailable text.
inline Next next(ITfContext *context, TfEditCookie ec, wchar_t mark, bool move) {
  auto caret = selection(context, ec);
  BOOL empty = FALSE;
  if (!caret || caret->IsEmpty(ec, &empty) != S_OK)
    return Next::Unknown;
  if (!empty)
    return Next::Different;
  ComRef<ITfRange> range;
  LONG moved = 0;
  if (caret->Clone(range.out()) != S_OK || !range ||
      FAILED(range->ShiftEnd(ec, 1, &moved, nullptr)))
    return Next::Unknown;
  wchar_t value{};
  ULONG count = 0;
  if (moved != 1 || FAILED(range->GetText(ec, 0, &value, 1, &count)) || count == 0) {
    ComRef<ITfRange> end;
    BOOL equal = FALSE;
    return context->GetEnd(ec, end.out()) == S_OK && end &&
                   caret->IsEqualStart(ec, end.get(), TF_ANCHOR_END, &equal) == S_OK && equal
               ? Next::Different
               : Next::Unknown;
  }
  if (value != mark)
    return Next::Different;
  if (move) {
    TF_SELECTION after{range.get(), {TF_AE_NONE, FALSE}};
    if (range->Collapse(ec, TF_ANCHOR_END) != S_OK || context->SetSelection(ec, 1, &after) != S_OK)
      return Next::Different;
  }
  return Next::Match;
}

struct Fresh {
  wchar_t open;
  wchar_t close;
  ComRef<ITfRange> anchor;
  bool claimed = false;

  bool matches(ITfRange *caret, TfEditCookie ec, ComRef<ITfRange> &both) const {
    BOOL equal = FALSE;
    LONG moved = 0;
    wchar_t text[2]{};
    ULONG count = 0;
    return anchor && caret->IsEqualStart(ec, anchor.get(), TF_ANCHOR_START, &equal) == S_OK &&
           equal && caret->Clone(both.out()) == S_OK && both &&
           SUCCEEDED(both->ShiftStart(ec, -1, &moved, nullptr)) && moved == -1 &&
           SUCCEEDED(both->ShiftEnd(ec, 1, &moved, nullptr)) && moved == 1 &&
           SUCCEEDED(both->GetText(ec, 0, text, 2, &count)) && count == 2 && text[0] == open &&
           text[1] == close;
  }
};

// K cannot return an already claimed key to every application. Recheck, then
// replace exactly one range. A refusal never creates pending deletion work.
inline bool backspace(ITfContext *context, TfEditCookie ec, const Fresh &fresh, bool execute) {
  auto caret = selection(context, ec);
  BOOL empty = FALSE;
  if (!caret || caret->IsEmpty(ec, &empty) != S_OK)
    return false;
  ComRef<ITfRange> both;
  const bool exact = empty && fresh.matches(caret.get(), ec, both);
  if (!execute)
    return exact;
  if (exact) {
    caret = std::move(both);
  } else if (empty) {
    ComRef<ITfRange> before;
    LONG moved = 0;
    if (caret->Clone(before.out()) != S_OK || !before ||
        FAILED(before->ShiftStart(ec, -2, &moved, nullptr)) || !moved)
      return false;
    wchar_t text[2]{};
    ULONG count = 0;
    if (FAILED(before->GetText(ec, 0, text, 2, &count)) || !count ||
        count != static_cast<ULONG>(-moved))
      return false;
    const bool low = IS_LOW_SURROGATE(text[count - 1]);
    if (low && (count != 2 || !IS_HIGH_SURROGATE(text[0])))
      return false;
    if (IS_HIGH_SURROGATE(text[count - 1]))
      return false;
    const LONG units = low ? -2 : -1;
    if (FAILED(caret->ShiftStart(ec, units, &moved, nullptr)) || moved != units)
      return false;
  }
  return caret->SetText(ec, 0, L"", 0) == S_OK;
}
} // namespace fusion::tsf::pair_edit
