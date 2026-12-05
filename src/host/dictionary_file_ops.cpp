#include "dictionary_file_ops.hpp"

#include <chrono>
#include <thread>

namespace fusion::host {

DWORD delete_dictionary_file(const std::filesystem::path &file) {
  // One Host operation, bounded below the existing settings deadline.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(750);
  while (!DeleteFileW(file.c_str())) {
    const DWORD reason = GetLastError();
    if (reason != ERROR_SHARING_VIOLATION || std::chrono::steady_clock::now() >= deadline) {
      return reason;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return ERROR_SUCCESS;
}

} // namespace fusion::host
