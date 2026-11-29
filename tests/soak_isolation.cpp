// The pure predicate behind the soak's Host-log isolation gate.
#include "fusion/fcitx_user_data_isolation.hpp"

#include <cstdio>
#include <string>

int main() {
  const std::string passing = std::string("[FusionHost] WARNING: ") +
                              fusion::kFcitxUserDataDisabledAnnouncement +
                              " (no persistence, no user dictionary)\n";
  if (!fusion::host_reports_user_data_disabled(passing)) {
    std::fprintf(stderr, "FAIL the Host's DISABLED announcement was not recognized\n");
    return 1;
  }
  const std::string failing = "[FusionHost] Fcitx user path: standard (per-user Fcitx paths)\n";
  if (fusion::host_reports_user_data_disabled(failing)) {
    std::fprintf(stderr, "FAIL a Host with user data enabled passed the isolation check\n");
    return 2;
  }
  std::puts("PASS soak isolation predicate");
  return 0;
}
