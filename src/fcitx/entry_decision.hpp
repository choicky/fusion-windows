#pragma once

#include <algorithm>
#include <array>
#include <optional>
#include <string>

namespace fusion::entry {
inline bool counts(const std::wstring &key, bool folder) {
  if (key == L"explorer.exe")
    return folder;
  constexpr std::array ignored{L"fusiontray.exe", L"fusionsettings.exe",
      L"searchhost.exe", L"searchapp.exe", L"searchui.exe", L"startmenuexperiencehost.exe",
      L"shellexperiencehost.exe", L"shellhost.exe", L"textinputhost.exe", L"taskhostw.exe",
      L"applicationframehost.exe", L"ctfmon.exe", L"lockapp.exe", L"systemsettings.exe",
      L"widgets.exe", L"sihost.exe", L"dwm.exe", L"svchost.exe", L"winlogon.exe"};
  return !key.empty() && std::find(ignored.begin(), ignored.end(), key) == ignored.end();
}

class FocusHistory {
  std::wstring last_;
public:
  bool observe(const std::wstring &key, bool folder, bool &changed) {
    if (!counts(key, folder))
      return false;
    changed = last_ != key;
    last_ = key;
    return true;
  }
};

enum class Sharing { Window, Program, All };
enum class Reset { No, Program, All };

struct Visit {
  std::optional<bool> rule;
  bool first_only;
  bool first_process_visit;
  bool changed_application;
  bool new_window;
  bool unfinished;
  Sharing sharing;
  Reset reset;
  bool default_active;
  std::optional<bool> application_state;
  std::optional<bool> shared_state;
};

// No answer leaves the live engine state alone. The caller consumes the
// visit even when this window has unfinished input.
constexpr std::optional<bool> decide(const Visit &v) {
  if (v.unfinished)
    return {};
  if (v.rule) {
    if (v.first_only ? v.first_process_visit : v.changed_application)
      return v.rule;
    return v.application_state;
  }
  if (v.sharing == Sharing::All && v.shared_state)
    return v.shared_state;
  if (v.changed_application && v.reset != Reset::No && v.sharing != Sharing::All)
    return v.default_active;
  if (v.sharing == Sharing::Program && v.application_state)
    return v.application_state;
  return v.new_window ? std::optional<bool>(v.default_active) : std::nullopt;
}
} // namespace fusion::entry
