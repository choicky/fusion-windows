#include "host/package_paths.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <system_error>
#include <vector>

namespace fusion::host {

namespace {

constexpr wchar_t kBinDirectoryName[] = L"bin";
constexpr wchar_t kLanguageModelFileName[] = L"zh_CN.lm";
constexpr char kLanguageModelEnvironment[] = "LIBIME_MODEL_DIRS";
constexpr char kLanguageModelRelativeDirectory[] = "lib/libime";

std::filesystem::path current_executable() {
  std::vector<wchar_t> buffer(MAX_PATH);
  for (;;) {
    const DWORD length =
        GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0) {
      return {};
    }
    if (length < buffer.size()) {
      return std::filesystem::path(std::wstring(buffer.data(), length));
    }
    buffer.resize(buffer.size() * 2);
  }
}

std::string narrow(const std::filesystem::path &path) {
  return path.string();
}

} // namespace

std::filesystem::path package_root_for_executable(const std::filesystem::path &executable) {
  if (executable.empty()) {
    return {};
  }
  const auto bin = executable.parent_path();
  if (bin.empty() || _wcsicmp(bin.filename().c_str(), kBinDirectoryName) != 0) {
    return {};
  }
  return bin.parent_path();
}

std::filesystem::path language_model_directory(const std::filesystem::path &package_root) {
  if (package_root.empty()) {
    return {};
  }
  return package_root / L"lib" / L"libime";
}

std::string language_model_relative_directory() {
  return kLanguageModelRelativeDirectory;
}

PackagePaths resolve_package_paths(bool *ok, std::string *error) {
  PackagePaths paths;
  paths.executable = current_executable();
  paths.package_root = package_root_for_executable(paths.executable);
  paths.language_model_relative_directory = language_model_relative_directory();
  if (paths.package_root.empty()) {
    *ok = false;
    *error = "FusionHost.exe is not directly inside a bin directory: " +
             narrow(paths.executable);
    return paths;
  }
  paths.language_model_file =
      language_model_directory(paths.package_root) / kLanguageModelFileName;
  *ok = true;
  return paths;
}

bool configure_language_model_environment(PackagePaths *paths, std::string *error) {
  bool ok = false;
  *paths = resolve_package_paths(&ok, error);
  if (!ok) {
    return false;
  }

  std::error_code ec;
  if (!std::filesystem::is_regular_file(paths->language_model_file, ec) || ec) {
    *error = "the language model is missing: " + narrow(paths->language_model_file);
    return false;
  }

  // Set the variable first, then pin the working directory it is relative to. A
  // failure of either step clears the variable again, so the caller never gets a
  // half-configured process.
  if (_putenv_s(kLanguageModelEnvironment, kLanguageModelRelativeDirectory) != 0) {
    *error = "cannot set LIBIME_MODEL_DIRS";
    return false;
  }
  std::filesystem::current_path(paths->package_root, ec);
  if (ec) {
    _putenv_s(kLanguageModelEnvironment, "");
    *error = "cannot set the package working directory " + narrow(paths->package_root) + ": " +
             ec.message();
    return false;
  }
  return true;
}

} // namespace fusion::host
