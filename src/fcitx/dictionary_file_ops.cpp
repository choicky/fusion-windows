#include "dictionary_file_ops.hpp"

#include <algorithm>
#include <system_error>
#include <thread>
#include <windows.h>

namespace fusion {
namespace {

using Clock = std::chrono::steady_clock;
constexpr auto retry_interval = std::chrono::milliseconds(10);

template <typename Operation>
SettingsStatus run_file_operation(Operation operation, DWORD retry_on,
                                  std::chrono::milliseconds retry_budget,
                                  const char *failure, std::string &error) {
  const auto deadline = Clock::now() + retry_budget;
  DWORD reason;
  do {
    if (operation()) {
      return SettingsStatus::Ok;
    }
    reason = GetLastError();
    if (reason != retry_on) {
      break;
    }
    std::this_thread::sleep_until(std::min(Clock::now() + retry_interval, deadline));
  } while (Clock::now() < deadline);

  if (reason == ERROR_SHARING_VIOLATION && reason == retry_on) {
    error = "The dictionary is still being loaded. Try again shortly.";
    return SettingsStatus::Busy;
  }

  error = failure + std::error_code(static_cast<int>(reason), std::system_category()).message();
  return SettingsStatus::Error;
}

} // namespace

SettingsStatus delete_dictionary_file(const std::filesystem::path &file,
                                      std::chrono::milliseconds retry_budget, std::string &error) {
  return run_file_operation([&] { return DeleteFileW(file.c_str()); }, ERROR_SHARING_VIOLATION,
                            retry_budget, "The dictionary file could not be deleted: ", error);
}

SettingsStatus replace_dictionary_file(const std::filesystem::path &staged,
                                       const std::filesystem::path &installed, bool replacing,
                                       std::chrono::milliseconds retry_budget, std::string &error) {
  // MoveFileExW reports access denied when the loader has the installed file open.
  return run_file_operation(
      [&] { return MoveFileExW(staged.c_str(), installed.c_str(), replacing ? MOVEFILE_REPLACE_EXISTING : 0); },
      replacing ? ERROR_ACCESS_DENIED : ERROR_SUCCESS, retry_budget,
      "The dictionary file could not be replaced: ", error);
}

} // namespace fusion
