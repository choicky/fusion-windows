#pragma once

#include "entry_decision.hpp"
#include "fusion/settings.hpp"
#include <fcitx-config/configuration.h>
#include <fcitx-config/iniparser.h>
#include <fcitx-config/rawconfig.h>
#include <fcitx-utils/standardpaths.h>
#include <fcitx/globalconfig.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/instance.h>
#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>
#include <windows.h>

namespace fusion::entry {
inline constexpr char config_file[] = "conf/fusion-application-state.conf";
inline constexpr char windows_default[] = "True";
inline constexpr std::size_t recent_limit = 16;
struct Terminal {
  const char *executable;
  const char *label;
};
inline constexpr Terminal terminals[] = {
    {"WindowsTerminal.exe", "Windows Terminal"},
    {"conhost.exe", "命令提示符和 PowerShell（传统控制台）"},
    {"wezterm-gui.exe", "WezTerm"},
    {"mintty.exe", "Git Bash（mintty）"},
    {"Xshell.exe", "Xshell"},
    {"XshellCore.exe", "Xshell"},
    {"ConEmu64.exe", "ConEmu 和 Cmder"},
    {"ConEmu.exe", "ConEmu 和 Cmder"},
    {"putty.exe", "PuTTY"},
    {"alacritty.exe", "Alacritty"},
    {"MobaXterm.exe", "MobaXterm"},
    {"SecureCRT.exe", "SecureCRT"},
    {"Tabby.exe", "Tabby"},
    {"WindTerm.exe", "WindTerm"},
    {"kitty.exe", "KiTTY"},
    {"kitty_portable.exe", "KiTTY"},
    {"Hyper.exe", "Hyper"},
};

enum class PairMode { Off, Caret, Left };

struct PairRule {
  PairMode mode = PairMode::Off;
  std::string_view focus_class;

  PairMode resolve(bool matches) const {
    return focus_class.empty() || matches ? mode : PairMode::Off;
  }
};

// Input is the normalized executable identity. Only the Host owns this list.
inline PairRule pair_rule(std::wstring_view key) {
  static constexpr struct {
    std::wstring_view process;
    PairRule rule;
  } rules[] = {
      {L"notepad.exe", {PairMode::Caret, {}}},
      {L"winword.exe", {PairMode::Caret, {}}},
      {L"code.exe", {PairMode::Left, {}}},
      {L"foxitpdfreader.exe", {PairMode::Left, {}}},
      {L"wps.exe", {PairMode::Left, "_WwG"}},
      {L"wxwork.exe", {PairMode::Left, "WeWorkWindow"}},
  };
  for (const auto &item : rules)
    if (item.process == key)
      return item.rule;
  return {};
}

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
    for (const auto &terminal : terminals)
      result.insert(identity(terminal.executable));
    return result;
  }();
  return names.contains(key);
}

inline constexpr bool default_enabled = true;
inline constexpr bool default_first_only = false;

FCITX_CONFIGURATION(
    ApplicationRow,
    fcitx::Option<std::string> name{this, "Name", "Name"};
    fcitx::Option<std::string> state{this, "State", "State"};)

FCITX_CONFIGURATION(
    ApplicationConfig,
    fcitx::Option<bool> enabled{this, "Enabled", "Enabled", default_enabled};
    fcitx::Option<bool> first_only{this, "FirstOnly", "FirstOnly", default_first_only};
    fcitx::Option<std::vector<ApplicationRow>> rows{this, "Rules", "Rules", {}};
    fcitx::HiddenOption<bool> migrated{this, "Migrated", "Migrated", false};)

struct Rules {
  bool enabled = default_enabled;
  bool first_only = default_first_only;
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

  bool equivalent(const Rules &other) const {
    return enabled == other.enabled && first_only == other.first_only &&
           std::equal(overrides.begin(), overrides.end(), other.overrides.begin(),
                      other.overrides.end(), [](const auto &a, const auto &b) {
                        return a.first == b.first && a.second.state == b.second.state;
                      });
  }

  static std::optional<Rules> parse(const SettingsValue &value, std::string *error = nullptr) {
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
    for (const auto &[name, state] : value.entries.at("Rules").entries) {
      if (state.is_map || !rules.insert(name, state.scalar)) {
        // Report the row in UTF-8 map order, never the submitted name.
        if (error)
          *error = std::to_string(rules.overrides.size());
        return {};
      }
    }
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
        auto &labels = option.properties.entries["TerminalLabels"] = SettingsValue::object();
        for (const auto &terminal : terminals) {
          builtins.entries[terminal.executable] = SettingsValue::string("English");
          labels.entries[terminal.executable] = SettingsValue::string(terminal.label);
        }
      }
      type.options.push_back(std::move(option));
    }
    return {rules.values(), {std::move(type)}};
  }

  void load(const ApplicationConfig &config) {
    rules = {};
    migrated = *config.migrated;
    rules.enabled = *config.enabled;
    rules.first_only = *config.first_only;
    for (const auto &row : *config.rows)
      rules.insert(*row.name, *row.state);
  }

  bool save(const Rules &next) const {
    ApplicationConfig config;
    config.enabled.setValue(next.enabled);
    config.first_only.setValue(next.first_only);
    config.migrated.setValue(true);
    std::vector<ApplicationRow> rows;
    for (const auto &[key, rule] : next.overrides) {
      auto &row = rows.emplace_back();
      row.name.setValue(rule.name);
      row.state.setValue(rule.state);
    }
    config.rows.setValue(std::move(rows));
    return fcitx::safeSaveAsIni(config, config_file);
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
    ApplicationConfig raw;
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
