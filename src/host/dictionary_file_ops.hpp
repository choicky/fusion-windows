#pragma once

#include "fusion/settings_protocol.hpp"

#include <chrono>
#include <filesystem>
#include <string>

namespace fusion::host {

inline constexpr auto settings_request_wait = std::chrono::seconds(2);

SettingsStatus delete_dictionary_file(const std::filesystem::path &file, std::string &error);
SettingsStatus replace_dictionary_file(const std::filesystem::path &staged,
                                       const std::filesystem::path &installed, bool replacing,
                                       std::string &error);

} // namespace fusion::host
