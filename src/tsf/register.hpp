#pragma once

// Reversible development registration for the Stage 2.5 TSF text service.
//
// DllRegisterServer/DllUnregisterServer are invoked by an elevated regsvr32
// (see tools/tsf/*.cmd). Persistent cross-process registration requires the
// HKLM CTF\TIP writes that ITfInputProcessorProfiles::Register/RegisterProfile
// perform, which a non-elevated token cannot create (D072 §14 registration
// observation). Everything written here is removed by the unregister path.

#include <windows.h>
#include <msctf.h>

#include <functional>
#include <string>
#include <vector>

namespace fusion::tsf {

HRESULT RegisterServer(HMODULE module);
HRESULT UnregisterServer();

// R76: exact product/profile/COM label and brand icon index used at registration.
inline constexpr const wchar_t *kFusionProductLabel = L"Fusion 输入法";

// Injection seam for registration tests only (never set by product code):
// passing nullptr restores the real HKLM registry, GetModuleFileNameW, installed
// keyboard LANGID list and CoCreateInstance TSF managers. Tests must pass fakes
// and never touch the real registry or TSF managers.
struct RegistrationDeps {
  std::function<std::wstring(HMODULE)> module_path;
  std::function<HRESULT(const std::wstring &module_path, const wchar_t *label)> write_com;
  std::function<HRESULT()> delete_com;
  std::function<std::vector<LANGID>()> langids;
  std::function<HRESULT(ITfInputProcessorProfiles **)> create_profiles;
  std::function<HRESULT(ITfCategoryMgr **)> create_categories;
};

void set_registration_deps_for_tests(const RegistrationDeps *deps);

} // namespace fusion::tsf
