#pragma once

#include "entry_decision.hpp"
#include "fusion/settings.hpp"
#include <fcitx-config/iniparser.h>
#include <fcitx-config/rawconfig.h>
#include <fcitx-utils/standardpaths.h>
#include <fcitx/globalconfig.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/instance.h>
#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <string>
#include <vector>
#include <windows.h>

namespace fusion::entry {
inline constexpr char config_file[] = "conf/fusion-application-state.conf";
inline constexpr char windows_default[] = "True";
inline constexpr std::size_t recent_limit = 16;
inline constexpr std::array terminals{"WindowsTerminal.exe", "conhost.exe", "wezterm-gui.exe",
                                      "mintty.exe", "Xshell.exe", "putty.exe", "alacritty.exe"};

inline std::wstring identity(const std::string &name) {
  if (name.empty() || name.size() > 4 * 255 ||
      name.find_first_of("\\/:*?\"<>|") != std::string::npos ||
      std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 32; }))
    return {};
  wchar_t text[255];
  const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(),
                                    static_cast<int>(name.size()), text, 255);
  if (n <= 4)
    return {};
  std::wstring key(n, L'\0');
  if (!LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text, n, key.data(), n,
                     nullptr, nullptr, 0) || !key.ends_with(L".exe"))
    return {};
  return key;
}

inline bool built_in(const std::wstring &key) {
  static const auto names = [] {
    std::set<std::wstring> result;
    for (auto name : terminals)
      result.insert(identity(name));
    return result;
  }();
  return names.contains(key);
}

struct Rules {
  bool enabled = true;
  bool first_only = false;
  // A disabled built-in is distinct from an explicit English rule.
  struct Rule { std::string name; std::string state; };
  std::map<std::wstring, Rule> overrides;

  std::optional<bool> lookup(const std::wstring &key) const {
    if (!enabled)
      return {};
    auto it = overrides.find(key);
    if (it != overrides.end()) {
      if (it->second.state == "Disabled")
        return {};
      return it->second.state == "Chinese";
    }
    if (built_in(key))
      return false;
    return {};
  }

  bool insert(const std::string &name, const std::string &state) {
    auto key = identity(name);
    if (key.empty() || (state != "Chinese" && state != "English" &&
                        !(state == "Disabled" && built_in(key))))
      return false;
    return overrides.emplace(key, Rule{name, state}).second;
  }

  SettingsValue values() const {
    auto result = SettingsValue::object();
    result.entries["Enabled"] = SettingsValue::string(enabled ? "True" : "False");
    result.entries["FirstOnly"] = SettingsValue::string(first_only ? "True" : "False");
    auto &rows = result.entries["Rules"] = SettingsValue::object();
    for (const auto &[key, rule] : overrides)
      rows.entries[rule.name] = SettingsValue::string(rule.state);
    return result;
  }

  static std::optional<Rules> parse(const SettingsValue &value) {
    if (!value.is_map || value.entries.size() != 3 || !value.entries.contains("Rules") ||
        !value.entries.at("Rules").is_map)
      return {};
    Rules rules;
    auto flag = [&](const char *name, bool &target) {
      auto it = value.entries.find(name);
      if (it == value.entries.end() || it->second.is_map)
        return false;
      target = it->second.scalar == "True";
      return target || it->second.scalar == "False";
    };
    if (!flag("Enabled", rules.enabled) || !flag("FirstOnly", rules.first_only))
      return {};
    for (const auto &[name, state] : value.entries.at("Rules").entries)
      if (state.is_map || !rules.insert(name, state.scalar))
        return {};
    return rules;
  }
};

struct Policy {
  Rules rules;
  bool migrated = false;
  std::vector<std::string> recent;

  void remember(const std::string &name, const std::wstring &key) {
    if (key.empty() || (!recent.empty() && recent.front() == name))
      return;
    std::erase_if(recent, [&](const auto &item) { return identity(item) == key; });
    recent.insert(recent.begin(), name);
    if (recent.size() > recent_limit)
      recent.pop_back();
  }

  SettingsValue applications() const {
    auto result = SettingsValue::object();
    for (std::size_t i = 0; i < recent.size(); ++i)
      result.entries[std::to_string(i)] = SettingsValue::string(recent[i]);
    return result;
  }

  // Keep the editable tree free of synthetic rows. The description carries
  // the same defaults and built-ins for Settings and the tray.
  SettingsSnapshot snapshot() const {
    SettingsConfigType type{"Applications", {}};
    const auto defaults = Rules{}.values();
    for (const auto &[name, value] : defaults.entries) {
      SettingsOptionDescription option{name, value.is_map ? "Map" : "Boolean", {}, value};
      if (name == "Rules") {
        auto &builtins = option.properties.entries["BuiltIn"] = SettingsValue::object();
        for (auto terminal : terminals)
          builtins.entries[terminal] = SettingsValue::string("English");
      }
      type.options.push_back(std::move(option));
    }
    return {rules.values(), {std::move(type)}};
  }

  void load(const fcitx::RawConfig &raw) {
    auto scalar = [](const fcitx::RawConfig &node, const char *name) {
      auto field = node.get(name);
      return field ? field->value() : std::string{};
    };
    rules = {};
    migrated = scalar(raw, "Migrated") == "True";
    rules.enabled = scalar(raw, "Enabled") != "False";
    rules.first_only = scalar(raw, "FirstOnly") == "True";
    if (auto list = raw.get("Rules")) {
      for (const auto &index : list->subItems()) {
        if (auto row = list->get(index))
          rules.insert(scalar(*row, "Name"), scalar(*row, "State"));
      }
    }
  }

  bool save(const Rules &next) const {
    fcitx::RawConfig raw;
    raw["Enabled"] = next.enabled ? "True" : "False";
    raw["FirstOnly"] = next.first_only ? "True" : "False";
    raw["Migrated"] = "True";
    unsigned i = 0;
    for (const auto &[key, rule] : next.overrides) {
      auto &row = raw["Rules"][std::to_string(i++)];
      row["Name"] = rule.name;
      row["State"] = rule.state;
    }
    return fcitx::safeSaveAsIni(raw, config_file);
  }

  // Never publish a marker ahead of the global write. A failed marker also
  // gates later explicit changes until we have secured the user's choice.
  bool migrate(fcitx::GlobalConfig &global) {
    if (migrated)
      return true;
    fcitx::RawConfig delta;
    delta["Behavior"]["ActiveByDefault"] = windows_default;
    global.load(delta, true);
    migrated = !fcitx::StandardPaths::global().skipUserPath() &&
               global.safeSave() && save(rules);
    return migrated;
  }

  void start(fcitx::Instance &instance) {
    fcitx::RawConfig raw;
    fcitx::readAsIni(raw, config_file);
    load(raw);
    migrate(instance.globalConfig());
    isolate(instance);
  }

  static void isolate(fcitx::Instance &instance) {
    instance.inputContextManager().setPropertyPropagatePolicy(fcitx::PropertyPropagatePolicy::No);
  }
};
} // namespace fusion::entry
