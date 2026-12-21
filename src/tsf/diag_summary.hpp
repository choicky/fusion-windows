#pragma once

#include <string>
#include <string_view>

namespace fusion::tsf::diag {
inline constexpr char image_field[] = "exe=";
inline constexpr std::size_t image_limit = 64;

// Only the image basename enters the summary. Empty/unavailable images have
// a fixed label. No caller-provided fields can be added through the basename.
inline std::string image_name(std::wstring_view path) {
  const auto name = path.substr(path.find_last_of(L"\\/") + 1, image_limit);
  std::string result;
  for (wchar_t c : name) {
    const bool allowed = (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') ||
                         (c >= L'0' && c <= L'9') || c == L'.' || c == L'_' || c == L'+' ||
                         c == L'-';
    result += allowed ? static_cast<char>(c) : '_';
  }
  return result.empty() ? "unknown" : result;
}
} // namespace fusion::tsf::diag
