// R58: the package-layout function is the one place that knows where the language
// model lives. This test is platform-path only; it never reads the real executable
// or the real package.

#include "host/package_paths.hpp"

#include <cstdio>
#include <filesystem>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const char *what) {
  if (condition) {
    std::printf("PASS %s\n", what);
  } else {
    std::printf("FAIL %s\n", what);
    ++failures;
  }
}

} // namespace

int main() {
  using fusion::host::language_model_directory;
  using fusion::host::language_model_relative_directory;
  using fusion::host::package_root_for_executable;

  const std::filesystem::path executable =
      std::filesystem::path(L"C:\\pkg") / L"bin" / L"FusionHost.exe";
  const std::filesystem::path root = package_root_for_executable(executable);
  check(root == std::filesystem::path(L"C:\\pkg"), "bin\\FusionHost.exe -> package root");

  const std::filesystem::path model_dir = language_model_directory(root);
  check(model_dir == std::filesystem::path(L"C:\\pkg") / L"lib" / L"libime",
        "package root -> lib\\libime");

  const std::string relative = language_model_relative_directory();
  check(relative == "lib/libime", "relative model directory is lib/libime");
  check(relative.find(':') == std::string::npos,
        "relative model directory contains no drive colon");

  check(package_root_for_executable(std::filesystem::path(L"C:\\pkg") / L"FusionHost.exe")
            .empty(),
        "an executable outside bin has no package root");
  check(package_root_for_executable(std::filesystem::path(L"C:\\pkg") / L"bin" / L"sub" /
                                    L"FusionHost.exe")
            .empty(),
        "an executable below bin\\sub has no package root");
  check(package_root_for_executable(std::filesystem::path(L"C:\\pkg") / L"BIN" /
                                    L"FusionHost.exe") ==
            std::filesystem::path(L"C:\\pkg"),
        "the bin directory name is matched without regard to case");
  check(package_root_for_executable(std::filesystem::path()).empty(),
        "an empty executable has no package root");
  check(language_model_directory(std::filesystem::path()).empty(),
        "an empty package root has no model directory");

  if (failures == 0) {
    std::printf("PASS package paths\n");
    return 0;
  }
  std::printf("FAIL package paths (%d)\n", failures);
  return 1;
}
