// The one isolation fact the soak reads from the Host's own stderr: user data is disabled.
#pragma once

#include <string>

namespace fusion {
namespace test {

constexpr const char *kFcitxUserDataDisabledAnnouncement =
    "FUSION_FCITX_SKIP_USER_PATH is set - Fcitx user data is DISABLED";

inline bool host_reports_user_data_disabled(const std::string &host_log) {
  return host_log.find(kFcitxUserDataDisabledAnnouncement) != std::string::npos;
}

} // namespace test
} // namespace fusion
