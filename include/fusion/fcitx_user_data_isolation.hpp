#pragma once

// The single fact both FusionHost and the soak harness need: when the Host starts
// with Fcitx user data disabled, it announces that on stderr.
//
// Interface: `host_reports_user_data_disabled` takes the Host's stderr/log text and
// returns true when it contains that announcement. It is a pure predicate and never
// throws.
#include <string>
#include <string_view>

namespace fusion {

constexpr const char kFcitxUserDataDisabledAnnouncement[] =
    "FUSION_FCITX_SKIP_USER_PATH is set - Fcitx user data is DISABLED";

inline bool host_reports_user_data_disabled(const std::string &host_log) noexcept {
  const std::string_view text(host_log.data(), host_log.size());
  return text.find(std::string_view(kFcitxUserDataDisabledAnnouncement)) != std::string_view::npos;
}

} // namespace fusion
