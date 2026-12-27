#pragma once

#include "fusion/settings.hpp"
#include <fcitx-config/iniparser.h>
#include <fcitx-config/rawconfig.h>
#include <fcitx-utils/standardpaths.h>
#include <fcitx/addoninstance.h>
#include <fcitx/addonmanager.h>
#include <opencc.h>

// Use the linked module's resolver, including its user-directory precedence.
const fcitx::StandardPaths &openCCStandardPath();

namespace fusion::traditional {
struct Profile {
  const char *file;
  const char *label;
};
inline constexpr Profile profiles[] = {
#include "traditional_profiles.inc"
};
inline constexpr char path[] = "conf/chttrans.conf";
inline constexpr char reverse[] = "tw2s.json";

// Run before enabling the on-demand addon. Its constructor reads the file and
// saveAll writes it even without a toggle. A rejected file must never reach it.
inline std::string validate(const fcitx::RawConfig &raw, bool exists, std::size_t &index) {
  constexpr auto invalid = "繁体设置无法使用，请重新选择繁体标准。";
  constexpr auto damaged = "繁体转换数据缺失或损坏，请修复安装。";
  try {
    const auto value = [&](const char *key) {
      const auto *field = raw.valueByPath(key);
      return field ? *field : std::string{};
    };
    const auto file = value("OpenCCS2TProfile");
    // Upstream comments out options equal to their defaults on shutdown.
    const auto backProfile = value("OpenCCT2SProfile");
    if (exists && ((raw.valueByPath("Engine") && value("Engine") != "OpenCC") ||
                   (!backProfile.empty() && backProfile != "default" && backProfile != reverse)))
      return invalid;
    if (auto keys = raw.get("Hotkey")) {
      for (const auto &key : keys->subItems())
        if (keys->get(key)->value() != "Control+Shift+F")
          return invalid;
    }
    index = 0;
    if (exists && !file.empty() && file != "default") {
      while (index < std::size(profiles) && file != profiles[index].file)
        ++index;
      if (index == std::size(profiles)) {
        index = 0;
        return invalid;
      }
    }
    using namespace fcitx;
    const auto &paths = openCCStandardPath();
    for (const char *name : {profiles[index].file, reverse}) {
      const auto resolved = paths.locate(StandardPathsType::PkgData, name);
      if (resolved.empty())
        return damaged;
      if (resolved != StandardPaths::fcitxPath("datadir") / "opencc" / name)
        return "个人 opencc 目录中的同名配置遮盖了安装包，请移走同名配置后重启输入法。";
      const auto bytes = resolved.u8string();
      opencc::SimpleConverter converter(std::string(bytes.begin(), bytes.end()));
      const bool back = name == reverse;
      if (converter.Convert(back ? "漢語轉換測試" : "汉语转换测试") !=
          (back ? "汉语转换测试" : "漢語轉換測試"))
        return damaged;
    }
    return {};
  } catch (const std::exception &) {
    return damaged;
  }
}

struct Output {
  bool admitted = false;
  SettingsValue state = SettingsValue::object();

  bool start() {
    fcitx::RawConfig raw;
    fcitx::readAsIni(raw, path);
    const auto exists = !fcitx::StandardPaths::global().locate(
        fcitx::StandardPathsType::PkgConfig, path).empty();
    std::size_t index = 0;
    auto problem = validate(raw, exists, index);
    admitted = problem.empty();
    bool enabled = false;
    if (auto list = raw.get("EnabledIM")) {
      for (const auto &key : list->subItems()) {
        const auto &name = list->get(key)->value();
        enabled |= name == "pinyin" || name == "shuangpin";
      }
    }
    auto choices = SettingsValue::object();
    for (std::size_t i = 0; i < std::size(profiles); ++i)
      choices.entries.emplace(std::to_string(i), SettingsValue::string(profiles[i].label));
    state.entries["Profiles"] = std::move(choices);
    state.entries["Problem"] = SettingsValue::string(problem);
    set(index, admitted && enabled);
    return admitted;
  }

  void set(std::size_t index, bool enabled) {
    state.entries["Profile"] = SettingsValue::string(std::to_string(index));
    state.entries["Enabled"] = SettingsValue::string(enabled ? "True" : "False");
  }

  SettingsStatus update(fcitx::AddonManager &manager, const SettingsValue &request, std::string &error) {
    const auto &fields = request.entries;
    if (!request.is_map || fields.size() != 2 || !fields.contains("Expected") || !fields.contains("Next"))
      return SettingsStatus::Invalid;
    if (fields.at("Expected") != state)
      return SettingsStatus::Conflict;
    const auto &next = fields.at("Next").entries;
    if (next.size() != 2 || !next.contains("Enabled") || !next.contains("Profile"))
      return SettingsStatus::Invalid;
    const auto &flag = next.at("Enabled").scalar;
    const bool enabled = flag == "True";
    const auto &selected = next.at("Profile").scalar;
    std::size_t index = 0;
    while (index < std::size(profiles) && selected != std::to_string(index))
      ++index;
    if ((!enabled && flag != "False") || index == std::size(profiles))
      return SettingsStatus::Invalid;
    fcitx::RawConfig raw;
    raw["Engine"] = "OpenCC";
    raw["OpenCCS2TProfile"] = profiles[index].file;
    raw["OpenCCT2SProfile"] = "default";
    if (enabled) {
      raw["EnabledIM/0"] = "pinyin";
      raw["EnabledIM/1"] = "shuangpin";
    }
    error = validate(raw, true, index);
    if (!error.empty())
      return SettingsStatus::Invalid;
    auto *addon = admitted ? manager.addon("chttrans", true) : nullptr;
    if ((admitted && !addon) || !fcitx::safeSaveAsIni(raw, path))
      return SettingsStatus::Error;
    if (addon)
      addon->reloadConfig();
    else
      state.entries["Problem"] = SettingsValue::string("繁体设置已修复，请重启输入法。");
    set(index, admitted && enabled);
    return SettingsStatus::Ok;
  }
};
} // namespace fusion::traditional
