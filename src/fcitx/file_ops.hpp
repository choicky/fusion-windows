#pragma once

#include "fusion/settings_protocol.hpp"

#include <chrono>
#include <filesystem>
#include <functional>
#include <string>

namespace fusion {

SettingsStatus delete_dictionary_file(const std::filesystem::path &file,
                                      std::chrono::milliseconds retry_budget, std::string &error);
SettingsStatus replace_dictionary_file(const std::filesystem::path &staged,
                                       const std::filesystem::path &installed, bool replacing,
                                       std::chrono::milliseconds retry_budget, std::string &error);

using ReplaceGuard = std::function<SettingsStatus(std::string &)>;
// `failure` opens the message reported when the bounded wait runs out, so each
// caller names the file it was replacing.
SettingsStatus replace_settings_file(const std::filesystem::path &staged,
                                     const std::filesystem::path &installed, bool replacing,
                                     std::chrono::milliseconds retry_budget,
                                     const ReplaceGuard &recheck, const char *failure,
                                     std::string &error);
// The bounded-wait deletion counterpart, for a user file the engine may still have
// open until a reload closes it. `recheck` runs before each attempt.
SettingsStatus delete_settings_file(const std::filesystem::path &file,
                                    std::chrono::milliseconds retry_budget,
                                    const ReplaceGuard &recheck, const char *failure,
                                    std::string &error);

} // namespace fusion
