#include "file_ops.hpp"

#include <algorithm>
#include <system_error>
#include <thread>
#include <windows.h>

namespace fusion {
namespace {

using Clock = std::chrono::steady_clock;
constexpr auto retry_interval = std::chrono::milliseconds(10);

template <typename Operation, typename Retry>
SettingsStatus run_file_operation(Operation operation, Retry can_retry,
                                  std::chrono::milliseconds retry_budget, const char *failure,
                                  std::string &error, const ReplaceGuard &recheck = {}) {
  const auto deadline = Clock::now() + retry_budget;
  DWORD reason;
  do {
    if (recheck) {
      const auto status = recheck(error);
      if (status != SettingsStatus::Ok) {
        return status;
      }
    }
    if (operation()) {
      return SettingsStatus::Ok;
    }
    reason = GetLastError();
    if (!can_retry(reason)) {
      break;
    }
    std::this_thread::sleep_until(std::min(Clock::now() + retry_interval, deadline));
  } while (Clock::now() < deadline);

  error = failure + std::error_code(static_cast<int>(reason), std::system_category()).message();
  return SettingsStatus::Error;
}

} // namespace

SettingsStatus delete_dictionary_file(const std::filesystem::path &file,
                                      std::chrono::milliseconds retry_budget, std::string &error) {
  bool sharing_violation = false;
  const auto status = run_file_operation(
      [&] { return DeleteFileW(file.c_str()); },
      [&](DWORD reason) { return sharing_violation = reason == ERROR_SHARING_VIOLATION; },
      retry_budget, "The dictionary file could not be deleted: ", error);
  if (status == SettingsStatus::Error && sharing_violation) {
    error = "The dictionary is still being loaded. Try again shortly.";
    return SettingsStatus::Busy;
  }
  return status;
}

SettingsStatus replace_dictionary_file(const std::filesystem::path &staged,
                                       const std::filesystem::path &installed, bool replacing,
                                       std::chrono::milliseconds retry_budget, std::string &error) {
  // MoveFileExW reports access denied when the loader has the installed file open.
  return run_file_operation(
      [&] { return MoveFileExW(staged.c_str(), installed.c_str(), replacing ? MOVEFILE_REPLACE_EXISTING : 0); },
      [&](DWORD reason) { return reason == static_cast<DWORD>(replacing ? ERROR_ACCESS_DENIED : ERROR_SUCCESS); },
      retry_budget,
      "The dictionary file could not be replaced: ", error);
}

SettingsStatus replace_settings_file(const std::filesystem::path &staged,
                                     const std::filesystem::path &installed, bool replacing,
                                     std::chrono::milliseconds retry_budget,
                                     const ReplaceGuard &recheck, const char *failure,
                                     std::string &error) {
  const auto status = run_file_operation(
      [&] { return MoveFileExW(staged.c_str(), installed.c_str(), replacing ? MOVEFILE_REPLACE_EXISTING : 0); },
      [](DWORD reason) { return reason == ERROR_ACCESS_DENIED || reason == ERROR_SHARING_VIOLATION; },
      retry_budget, failure, error, recheck);
  if (status != SettingsStatus::Error) {
    return status;
  }

  // A file can change during the final sleep or be created after the last check.
  // Keep the replacement error if its revision still matches.
  std::string check_error;
  const auto checked = recheck(check_error);
  if (checked != SettingsStatus::Ok) {
    error = std::move(check_error);
    return checked;
  }
  return status;
}

SettingsStatus delete_settings_file(const std::filesystem::path &file,
                                    std::chrono::milliseconds retry_budget,
                                    const ReplaceGuard &recheck, const char *failure,
                                    std::string &error) {
  return run_file_operation(
      [&] { return DeleteFileW(file.c_str()); },
      [](DWORD reason) {
        return reason == ERROR_ACCESS_DENIED || reason == ERROR_SHARING_VIOLATION;
      },
      retry_budget, failure, error, recheck);
}

} // namespace fusion
