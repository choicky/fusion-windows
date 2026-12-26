#pragma once

// R76 input indicator: GUID_LBI_INPUTMODE language-bar button and its lifetime
// controller. Lives in its own files under src/tsf so service.cpp only projects
// the currently focused eligible context into InputIndicatorController.
//
// Contract (windows-input-indicator.md, Windows presentation + D094):
// - Pure projection from existing policy/focus/sample facts. Never queries the
//   engine, never binds/connects/probes, never opens an edit session, never
//   requests text and never writes the open/close or conversion compartments.
// - Accessible text via GetText and GetTooltipString. OnClick/InitMenu/OnMenuSelect
//   are inert S_OK no-ops (Windows retains its own switcher).
// - GetIcon returns an independent caller-owned HICON on every call (caller calls
//   DestroyIcon); HC dynamic glyphs use system foreground/background colors; the
//   static monochrome brand F is used for BrandOnly (and verified in both HC
//   polarities). Default mode glyphs use embedded 32-bit alpha ICO families.
// - Notify the advised sink once per effective icon/text rendering change and
//   zero times for an unchanged state. Re-evaluate resources on observed
//   theme/contrast/scale changes and on the next icon request.
// - Unadvise, remove and release on partial startup, deactivation, teardown and
//   re-entrant callbacks. Break sink references and discard pending notifications.
// - Failures never block activation, typing or deactivation. At most one
//   opt-in diagnostic line with a fixed technical reason per failed activation
//   lifetime (no key, candidate, document or method text).

#include "tsf/com_ptr.hpp"
#include "tsf/input_indicator_decision.hpp"

#include <windows.h>
#include <msctf.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

namespace fusion::tsf {

struct InputIndicatorSharedState;

// Read-only visual environment facts (never changes process DPI awareness, theme
// or accent colors).
struct IndicatorEnvironment {
  bool high_contrast = false;
  COLORREF foreground = RGB(0, 0, 0);      // GetSysColor(COLOR_WINDOWTEXT)
  COLORREF background = RGB(255, 255, 255); // GetSysColor(COLOR_WINDOW)
  int dpi = 96;
  bool light_taskbar = false;
  bool operator==(const IndicatorEnvironment &) const = default;
};

constexpr bool light_taskbar_value(LSTATUS result, DWORD type, DWORD size, DWORD value) noexcept {
  return result == ERROR_SUCCESS && type == REG_DWORD && size == sizeof(DWORD) && value == 1;
}

IndicatorEnvironment read_indicator_environment() noexcept;
int indicator_small_icon_pixels(int dpi) noexcept;
const wchar_t *indicator_accessible_text(IndicatorGlyph glyph) noexcept;
double indicator_contrast_ratio(COLORREF a, COLORREF b) noexcept;

// Returns an independent caller-owned HICON (DestroyIcon by caller), or nullptr
// on resource failure. Never returns a shared/cached handle.
using IndicatorIconFactory = std::function<HICON(const IndicatorEnvironment &, IndicatorGlyph)>;
using IndicatorEnvironmentReader = std::function<IndicatorEnvironment()>;

// Embedded icon resource loader bound to `module`. In High Contrast:
// - dynamic glyphs (双/拼/英) are rendered with system foreground/background;
// - BrandOnly uses the static monochrome brand F (black F on white tile).
IndicatorIconFactory make_indicator_resource_icon_factory(HMODULE module);

struct InputIndicatorDeps {
  IndicatorEnvironmentReader environment; // empty -> read_indicator_environment
  IndicatorIconFactory icons;             // empty -> resource factory from icon_module
  HMODULE icon_module = nullptr;          // default: module containing this code
};

// Caller (TextService projection) supplies an IndicatorDisplayInput resolved
// from existing focus/compartment/InputScope/per-binding sample facts and calls
// project(). All decisions use decide_indicator_glyph (rows 1-7 in order).

class InputIndicatorController {
public:
  explicit InputIndicatorController(InputIndicatorDeps deps = {});
  ~InputIndicatorController();

  InputIndicatorController(const InputIndicatorController &) = delete;
  InputIndicatorController &operator=(const InputIndicatorController &) = delete;

  // Starts an activation's item on `mgr` (AddItem + shell sink advice through
  // ITfSource). Idempotent while active. Never throws and returns false on
  // failure leaving the controller cleanly inactive (Windows fallback remains).
  bool activate(ITfLangBarItemMgr *mgr) noexcept;

  // Idempotent full teardown for Deactivate/teardown/destructor: RemoveItem,
  // break sink references, release item and manager references, drop pending
  // notifications. Safe when called re-entrantly from a sink callback.
  void deactivate() noexcept;
  void projection_failed() noexcept;

  bool active() const noexcept { return active_; }
  bool item_mounted() const noexcept { return item_added_; }
  IndicatorGlyph current_glyph() const noexcept { return current_glyph_; }

  // Projects already-resolved focus + policy + per-binding mode sample facts.
  // Pure local computation and presentation update only.
  void project(const IndicatorDisplayInput &input) noexcept;



  // Cumulative observability counters (never affect behavior).
  std::uint64_t failure_log_count() const noexcept { return failure_log_count_; }
  std::uint64_t notification_count() const noexcept { return notification_count_; }
  std::uint64_t icon_request_count() const noexcept { return icon_request_count_; }

  // Non-owning COM item pointer for tests (null before first activate).
  ITfLangBarItemButton *item_com() const noexcept { return item_.get(); }

private:
  friend struct InputIndicatorSharedState;

  struct RenderedSignature {
    IndicatorGlyph glyph = IndicatorGlyph::BrandOnly;
    bool high_contrast = false;
    bool light_taskbar = false;
    int pixels = 16;
    COLORREF fg = 0; // nonzero-effective only in HC (system foreground)
    COLORREF bg = 0; // nonzero-effective only in HC (system background)
    bool operator==(const RenderedSignature &other) const noexcept {
      return glyph == other.glyph && high_contrast == other.high_contrast &&
             light_taskbar == other.light_taskbar && pixels == other.pixels && fg == other.fg && bg == other.bg;
    }
    bool operator!=(const RenderedSignature &other) const noexcept {
      return !(*this == other);
    }
  };

  void record_failure(const char *fixed_reason) noexcept;
  void apply_presentation();
  void unmount_item();
  void teardown_item();
  void flush_update();
  void on_item_icon_request();
  RenderedSignature compute_signature() const noexcept;

  InputIndicatorDeps deps_;
  std::shared_ptr<InputIndicatorSharedState> state_;
  ComRef<ITfLangBarItemMgr> mgr_;
  ComRef<ITfLangBarItemButton> item_;
  IndicatorGlyph current_glyph_ = IndicatorGlyph::BrandOnly;
  RenderedSignature last_notified_sig_{};
  bool last_notified_valid_ = false;
  std::uint64_t last_sink_generation_ = 0;
  std::uint64_t failure_log_count_ = 0;
  std::uint64_t notification_count_ = 0;
  std::uint64_t icon_request_count_ = 0;
  bool lifetime_open_ = false;
  bool failure_logged_ = false; // per activation lifetime
  bool active_ = false;
  bool item_added_ = false;
  bool in_update_ = false;
  bool changing_mount_ = false;
};

} // namespace fusion::tsf
