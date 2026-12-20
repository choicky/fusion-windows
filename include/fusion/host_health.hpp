#pragma once
#include <string>

namespace fusion {
inline constexpr wchar_t unhealthy_event_prefix[] = L"Local\\FusionHost-unhealthy-";

inline std::wstring unhealthy_event_name(const std::wstring &scope, unsigned long pid) {
  return unhealthy_event_prefix + scope + L"-" + std::to_wstring(pid);
}
} // namespace fusion
