#pragma once

#include "fusion/settings_protocol.hpp"
#include <windows.h>
#include <algorithm>
#include <optional>
#include <string>

namespace fusion::tray {
enum class Choice { Chinese, English, Unlisted };

inline std::optional<SettingsValue> traditional_toggle(const SettingsValue &current) {
  const auto &fields = current.entries;
  if (!fields.contains("Problem") || !fields.at("Problem").scalar.empty() ||
      !fields.contains("Profile") || !fields.contains("Enabled"))
    return {};
  const auto &flag = fields.at("Enabled").scalar;
  if (flag != "True" && flag != "False")
    return {};
  auto next = SettingsValue::object();
  next.entries["Enabled"] = SettingsValue::string(flag == "True" ? "False" : "True");
  next.entries["Profile"] = fields.at("Profile");
  return ipc::application_update(current, next);
}

inline std::wstring program_name(const std::string &value) {
  wchar_t name[256];
  const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.c_str(), -1, name, 256);
  if (n < 6 || value.find('\0') != std::string::npos)
    return {};
  return std::wstring(name);
}

struct ApplicationMenu {
  std::uint64_t incarnation = 0;
  std::string name;
  SettingsValue policy;
  std::string stored;
  bool builtin = false;
  Choice checked = Choice::Unlisted;

  bool available() const { return incarnation && !name.empty(); }

  static ApplicationMenu read(std::uint64_t id, const SettingsSnapshot &snapshot,
                              const SettingsValue &recent) {
    const auto &fields = snapshot.values.entries;
    if (!id || !recent.entries.contains("0") || !fields.contains("Enabled") ||
        fields.at("Enabled").scalar != "True" || !fields.contains("Rules") ||
        !fields.at("Rules").is_map || snapshot.types.empty())
      return {};
    ApplicationMenu menu;
    menu.name = recent.entries.at("0").scalar;
    const auto wide = program_name(menu.name);
    if (wide.empty())
      return {};
    auto match = [&](const auto &row) {
      return CompareStringOrdinal(wide.c_str(), -1, program_name(row.first).c_str(), -1, TRUE) == CSTR_EQUAL;
    };
    const auto &options = snapshot.types.front().options;
    const auto option = std::find_if(options.begin(), options.end(),
                                     [](const auto &item) { return item.name == "Rules"; });
    if (option == options.end() || !option->properties.entries.contains("BuiltIn"))
      return {};
    const auto &presets = option->properties.entries.at("BuiltIn").entries;
    auto preset = std::find_if(presets.begin(), presets.end(), match);
    menu.builtin = preset != presets.end();
    const auto &rows = fields.at("Rules").entries;
    auto row = std::find_if(rows.begin(), rows.end(), match);
    menu.stored = row == rows.end() ? menu.name : row->first;
    const auto state = row != rows.end() ? row->second.scalar :
                       menu.builtin ? preset->second.scalar : "Disabled";
    if (state == "Chinese")
      menu.checked = Choice::Chinese;
    else if (state == "English")
      menu.checked = Choice::English;
    else if (state != "Disabled")
      return {};
    menu.policy = snapshot.values;
    menu.incarnation = id;
    return menu;
  }

  std::optional<SettingsValue> change(const ApplicationMenu &fresh, Choice selection) const {
    if (!available() || incarnation != fresh.incarnation || name != fresh.name ||
        policy != fresh.policy || selection == checked)
      return {};
    auto next = policy;
    auto &rows = next.entries.at("Rules").entries;
    if (selection == Choice::Unlisted && !builtin)
      rows.erase(stored);
    else
      rows[stored] = SettingsValue::string(selection == Choice::Chinese ? "Chinese" :
                                          selection == Choice::English ? "English" : "Disabled");
    return ipc::application_update(policy, next);
  }
};

void begin_application_menu(HWND window, HMENU menu, bool running);
void end_application_menu(HWND window, UINT command);
} // namespace fusion::tray
