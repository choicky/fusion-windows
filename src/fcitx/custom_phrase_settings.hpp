#pragma once

#include "fusion/settings.hpp"

#include <chrono>

namespace fcitx {
class Instance;
}

namespace fusion {

// Both functions run on the Fcitx event loop.
SettingsStatus read_custom_phrases(CustomPhraseSnapshot &snapshot, std::string &error);
SettingsStatus save_custom_phrases(fcitx::Instance &instance, const std::string &revision,
                                    const std::vector<CustomPhraseRow> &rows,
                                    std::chrono::milliseconds retry_budget,
                                    CustomPhraseSnapshot &snapshot, std::string &error);

} // namespace fusion
