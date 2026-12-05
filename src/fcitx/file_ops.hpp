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
SettingsStatus replace_custom_phrase_file(const std::filesystem::path &staged,
                                          const std::filesystem::path &installed, bool replacing,
                                          std::chrono::milliseconds retry_budget,
                                          const ReplaceGuard &recheck, std::string &error);

} // namespace fusion
