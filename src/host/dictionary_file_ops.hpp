#pragma once

#include <filesystem>
#include <windows.h>

namespace fusion::host {

DWORD delete_dictionary_file(const std::filesystem::path &file);

} // namespace fusion::host
