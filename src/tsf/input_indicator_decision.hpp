#pragma once

// R76 input indicator: pure display decision (no Win32/TSF types, no engine or
// IPC calls). Callers resolve focus FIRST (thread/document focus, push/pop), then
// pass only the destination context's still-valid sample facts to this function.
// It never queries the engine, never guesses a toggle and never writes the
// open/close or conversion compartments. Nothing in T/K admission, routing,
// composition, recovery or context_was_active reads its output.

#include "fusion/backend.hpp"

#include <cstdint>
#include <optional>

namespace fusion::tsf {

// The mode glyph Fusion presents on the taskbar language-bar item. BrandOnly
// means Fusion supplies no mode glyph (the item shows its static brand mark and
// neutral brand accessible text). Withdraw means Fusion's item must be removed
// and must never cover another IME.
enum class IndicatorGlyph { Withdraw, English, Shuangpin, Pinyin, BrandOnly };

// Current-context, already-validated observation for the focused top context.
// All policy facts come from existing TIP compartments / InputScope metadata
// without creating an edit session or requesting text.
struct IndicatorDisplayInput {
  bool fusion_active = false; // TIP activated and selected (row 1)
  // Observed keyboard open/close compartment: false = observed Ctrl+Space close
  // (row 2); nullopt or true falls through to current evidence. A reopen passes
  // true here and recomputes from the still-valid sample below.
  std::optional<bool> keyboard_open;
  // Established Host link and non-refused context readiness (row 3). Also false
  // when disconnection, incompatible Hello or bind refusal has been observed.
  bool host_link_established = false;
  // A focused top ITfContext exists (row 4 "missing context"). A lazy context
  // that exists but has no bound SemanticController yet still has this true.
  bool context_present = false;
  // Known Sensitive/password scope ONLY (InputScopeClass::Sensitive). An
  // Unknown InputScope is not a password and leaves this false.
  bool sensitive_scope = false;
  bool keyboard_disabled = false;  // GUID_COMPARTMENT_KEYBOARD_DISABLED true
  bool empty_context = false;      // GUID_COMPARTMENT_EMPTYCONTEXT true
  // Destination context's still-valid per-binding sample, or nullopt when there
  // is no valid sample (never borrowed from a previous window/context).
  std::optional<std::uint8_t> mode;
};

// Pure decision in the exact order of windows-input-indicator.md rows 1-7:
//   1 Withdraw -> 2 Ctrl+Space closed -> 3 Host/link unavailable -> 4 policy/absence
//   -> 5 unknown/no sample/other active/reserved codes -> 6 inactive -> 7 双/拼.
constexpr IndicatorGlyph decide_indicator_glyph(const IndicatorDisplayInput &input) {
  // 1. Another IME selected / Fusion deactivated.
  if (!input.fusion_active)
    return IndicatorGlyph::Withdraw;
  // 2. Ctrl+Space closed, even before the first key. Reopen (true) recomputes.
  if (input.keyboard_open.has_value() && !*input.keyboard_open)
    return IndicatorGlyph::English;
  // 3. Host absent, restarting, incompatible or link lost.
  if (!input.host_link_established)
    return IndicatorGlyph::English;
  // 4. Sensitive/password, disabled, empty or missing context.
  if (!input.context_present || input.sensitive_scope || input.keyboard_disabled ||
      input.empty_context)
    return IndicatorGlyph::English;
  // 5. New eligible context without a sample or unknown observation. Codes 4
  // (other active), 0 (unknown) and reserved codes 5..127 all display as BrandOnly.
  if (!input.mode.has_value())
    return IndicatorGlyph::BrandOnly;
  switch (*input.mode & input_mode_bits_mask) {
  case static_cast<std::uint8_t>(InputModeCode::Inactive): // 6. Inactive (Shift to English).
    return IndicatorGlyph::English;
  case static_cast<std::uint8_t>(InputModeCode::Shuangpin): // 7. Active shuangpin.
    return IndicatorGlyph::Shuangpin;
  case static_cast<std::uint8_t>(InputModeCode::Pinyin): // 7. Active full pinyin.
    return IndicatorGlyph::Pinyin;
  default: // 0 unknown, 4 other active and reserved 5..127: Brand only, never English.
    return IndicatorGlyph::BrandOnly;
  }
}

} // namespace fusion::tsf
