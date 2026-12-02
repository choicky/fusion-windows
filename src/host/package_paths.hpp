#pragma once

// R58: the one place that knows the package layout.
//
//   <package>\bin\FusionHost.exe
//   <package>\data\...                  Fcitx data (Fcitx5 derives this from the exe)
//   <package>\lib\libime\zh_CN.lm       the pinyin language model
//
// Fcitx5's Windows standard paths (upstream standardpaths_p_win.cpp) require the
// executable to be in a directory named "bin" and take its parent as the package
// base; this file applies the same rule to the language model. Nothing here uses a
// build-machine path or an unpinned current directory.
//
// libime reads LIBIME_MODEL_DIRS as a ':'-separated list (languagemodel.cpp). A
// Windows absolute path contains a drive colon and would be split into two entries,
// so the value handed to libime is the relative "lib/libime" after the process
// working directory has been pinned to the package root.

#include <filesystem>
#include <string>

namespace fusion::host {

struct PackagePaths {
  std::filesystem::path executable;
  std::filesystem::path package_root;
  std::filesystem::path language_model_file;
  std::string language_model_relative_directory; // "lib/libime"
};

// Pure: <package>\bin\<name> -> <package>. Returns an empty path when the
// executable is not directly inside a directory named "bin".
std::filesystem::path package_root_for_executable(const std::filesystem::path &executable);

// Pure: <package_root>\lib\libime.
std::filesystem::path language_model_directory(const std::filesystem::path &package_root);

// Pure: "lib/libime" (forward slashes; never contains ':').
std::string language_model_relative_directory();

// The current executable and its package paths. `ok` is set false and `error`
// explains why when the executable is not directly inside a bin directory.
PackagePaths resolve_package_paths(bool *ok, std::string *error);

// Resolves the package paths and requires <package>\lib\libime\zh_CN.lm to be a
// regular file. On success it pins the process working directory to the package
// root and sets LIBIME_MODEL_DIRS to the relative directory, so libime finds the
// packaged model before the pinyin addon loads. Returns true only when both
// process changes succeeded; on failure nothing is left changed and `error` says
// why. The caller must not construct the Fcitx backend unless this returns true.
bool configure_language_model_environment(PackagePaths *paths, std::string *error);

} // namespace fusion::host
