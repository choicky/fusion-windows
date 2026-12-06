#pragma once

#include "fusion/settings.hpp"

#include <chrono>
#include <string>

namespace fcitx {
class Instance;
}

namespace fusion {

// Read/list run on the Fcitx event loop; the mutating functions also reload the engine
// in the same callback, so they all take the Instance and a bounded retry budget.
SettingsStatus list_quick_phrase_sets(QuickPhraseSetList &list, std::string &error);
SettingsStatus read_quick_phrase_set(const std::string &name, QuickPhraseSnapshot &snapshot,
                                     std::string &error);
SettingsStatus save_quick_phrase_set(fcitx::Instance &instance, const std::string &name,
                                     const std::string &revision,
                                     const std::vector<QuickPhraseEntry> &entries,
                                     std::chrono::milliseconds retry_budget,
                                     QuickPhraseSnapshot &snapshot, std::string &error);
SettingsStatus restore_quick_phrase_set(fcitx::Instance &instance, const std::string &name,
                                        std::chrono::milliseconds retry_budget,
                                        QuickPhraseSnapshot &snapshot, std::string &error);
SettingsStatus set_quick_phrase_set_enabled(fcitx::Instance &instance, const std::string &name,
                                            bool enabled, QuickPhraseSetList &list,
                                            std::string &error);

} // namespace fusion
