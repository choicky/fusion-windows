#include "tsf/register.hpp"

#include "tsf/diag.hpp"
#include "tsf/guids.hpp"

#include <msctf.h>
#include <objbase.h>

#include <cstdio>
#include <cwchar>
#include <set>
#include <string_view>
#include <vector>

namespace fusion::tsf {

namespace {

const RegistrationDeps *g_test_deps = nullptr; // null in product code

std::wstring default_module_path(HMODULE module) {
  wchar_t path[MAX_PATH] = {};
  if (module != nullptr) {
    const DWORD n = GetModuleFileNameW(module, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
      return L"";
  }
  return std::wstring(path);
}

LSTATUS set_registry_value(HKEY key, const wchar_t *name, const wchar_t *value) {
  return RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE *>(value),
                        static_cast<DWORD>((std::wcslen(value) + 1) * sizeof(wchar_t)));
}

HRESULT write_com_registration(const std::wstring &module_path, const wchar_t *label) {
  wchar_t clsid_text[64];
  StringFromGUID2(CLSID_FusionTsfTextService, clsid_text, 64);
  wchar_t key_path[256];
  swprintf(key_path, std::size(key_path), L"SOFTWARE\\Classes\\CLSID\\%ls", clsid_text);
  HKEY clsid_key = nullptr;
  LSTATUS status = RegCreateKeyExW(HKEY_LOCAL_MACHINE, key_path, 0, nullptr, 0, KEY_SET_VALUE,
                                  nullptr, &clsid_key, nullptr);
  if (status != ERROR_SUCCESS) {
    return HRESULT_FROM_WIN32(status);
  }
  status = set_registry_value(clsid_key, nullptr, label);
  HKEY server_key = nullptr;
  if (status == ERROR_SUCCESS) {
    status = RegCreateKeyExW(clsid_key, L"InprocServer32", 0, nullptr, 0, KEY_SET_VALUE, nullptr,
                             &server_key, nullptr);
  }
  if (status == ERROR_SUCCESS) {
    status = set_registry_value(server_key, nullptr, module_path.c_str());
  }
  if (status == ERROR_SUCCESS) {
    status = set_registry_value(server_key, L"ThreadingModel", L"Apartment");
  }
  if (server_key != nullptr) {
    RegCloseKey(server_key);
  }
  RegCloseKey(clsid_key);
  return status == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(status);
}

HRESULT delete_com_registration() {
  wchar_t clsid_text[64];
  StringFromGUID2(CLSID_FusionTsfTextService, clsid_text, 64);
  wchar_t key_path[256];
  swprintf(key_path, std::size(key_path), L"SOFTWARE\\Classes\\CLSID\\%ls", clsid_text);
  const LSTATUS status = RegDeleteTreeW(HKEY_LOCAL_MACHINE, key_path);
  return status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND ? S_OK
                                                                   : HRESULT_FROM_WIN32(status);
}

HRESULT create_profiles_default(ITfInputProcessorProfiles **out) {
  *out = nullptr;
  return CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
                          IID_ITfInputProcessorProfiles, reinterpret_cast<void **>(out));
}

HRESULT create_categories_default(ITfCategoryMgr **out) {
  *out = nullptr;
  return CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER, IID_ITfCategoryMgr,
                          reinterpret_cast<void **>(out));
}

RegistrationDeps production_deps() {
  RegistrationDeps deps;
  deps.module_path = default_module_path;
  deps.write_com = write_com_registration;
  deps.delete_com = delete_com_registration;
  deps.create_profiles = create_profiles_default;
  deps.create_categories = create_categories_default;
  return deps;
}

RegistrationDeps effective_deps() {
  if (g_test_deps != nullptr)
    return *g_test_deps; // copy: test callbacks stay valid even if seam reset
  return production_deps();
}

const wchar_t *kProfileDescription = kFusionProductLabel;

} // namespace

void set_registration_deps_for_tests(const RegistrationDeps *deps) { g_test_deps = deps; }

HRESULT RegisterServer(HMODULE module) {
  const RegistrationDeps deps = effective_deps();
  const std::wstring module_path = deps.module_path ? deps.module_path(module) : L"";
  if (module_path.empty()) {
    return E_FAIL;
  }
  HRESULT result = deps.write_com(module_path, kProfileDescription);
  // WOW64 redirects the COM class. Only the x64 DLL owns shared TSF state.
  if constexpr (sizeof(void *) == 4)
    return result;
  if (FAILED(result)) {
    return result;
  }
  ITfInputProcessorProfiles *profiles_raw = nullptr;
  result = deps.create_profiles(&profiles_raw);
  if (FAILED(result) || profiles_raw == nullptr) {
    return FAILED(result) ? result : E_FAIL;
  }
  result = profiles_raw->Register(CLSID_FusionTsfTextService);
  if (FAILED(result)) {
    profiles_raw->Release();
    return result;
  }
  ITfInputProcessorProfileMgr *profile_mgr_raw = nullptr;
  result = profiles_raw->QueryInterface(IID_ITfInputProcessorProfileMgr,
                                        reinterpret_cast<void **>(&profile_mgr_raw));
  if (FAILED(result) || profile_mgr_raw == nullptr) {
    profiles_raw->Release();
    return FAILED(result) ? result : E_FAIL;
  }
  ITfCategoryMgr *category_raw = nullptr;
  result = deps.create_categories(&category_raw);
  if (FAILED(result) || category_raw == nullptr) {
    profile_mgr_raw->Release();
    profiles_raw->Release();
    return FAILED(result) ? result : E_FAIL;
  }
  const wchar_t *icon_file = module_path.c_str();
  const ULONG icon_cch = static_cast<ULONG>(module_path.size());
  // Brand icon group is index 0. Registration does not depend on loaded layouts.
  result = profile_mgr_raw->RegisterProfile(
      CLSID_FusionTsfTextService, kFusionLanguage, GUID_FusionTsfProfile, kProfileDescription,
      static_cast<ULONG>(std::wcslen(kProfileDescription)), icon_file, icon_cch, 0, 0, 0, TRUE, 0);
  if (SUCCEEDED(result))
    result = profiles_raw->EnableLanguageProfile(CLSID_FusionTsfTextService, kFusionLanguage,
                                                 GUID_FusionTsfProfile, TRUE);
  if (SUCCEEDED(result))
    result = category_raw->RegisterCategory(CLSID_FusionTsfTextService, GUID_TFCAT_TIP_KEYBOARD,
                                            CLSID_FusionTsfTextService);
  // Stage 5: TSF consults ITfDisplayAttributeProvider only for TIPs in this
  // category (composition styling of the Fcitx preedit format).
  if (SUCCEEDED(result))
    result = category_raw->RegisterCategory(CLSID_FusionTsfTextService,
                                            GUID_TFCAT_DISPLAYATTRIBUTEPROVIDER,
                                            CLSID_FusionTsfTextService);
  // R49/D089: the taskbar search box (SearchHost, an AppContainer) only asks a TIP to
  // activate when it declares immersive support. That is the whole of what this category
  // does here — the TIP still reaches the Host through the same pipe, and no other
  // AppContainer or LPAC application is claimed to work.
  if (SUCCEEDED(result))
    result = category_raw->RegisterCategory(CLSID_FusionTsfTextService,
                                            GUID_TFCAT_TIPCAP_IMMERSIVESUPPORT,
                                            CLSID_FusionTsfTextService);
  // R76: taskbar system-tray / non-immersive language-bar icon support for the
  // input-mode item. Removed symmetrically in UnregisterServer. Grants no
  // secure-mode, conversion or general AppContainer capability.
  if (SUCCEEDED(result))
    result = category_raw->RegisterCategory(CLSID_FusionTsfTextService,
                                            GUID_TFCAT_TIPCAP_SYSTRAYSUPPORT,
                                            CLSID_FusionTsfTextService);
  category_raw->Release();
  profile_mgr_raw->Release();
  profiles_raw->Release();
  return result;
}

HRESULT UnregisterServer() {
  const RegistrationDeps deps = effective_deps();
  if constexpr (sizeof(void *) == 4)
    return deps.delete_com();
  ITfInputProcessorProfiles *profiles_raw = nullptr;
  HRESULT result = deps.create_profiles(&profiles_raw);
  if (FAILED(result) || profiles_raw == nullptr) {
    return FAILED(result) ? result : E_FAIL;
  }
  ITfCategoryMgr *category_raw = nullptr;
  result = deps.create_categories(&category_raw);
  if (FAILED(result) || category_raw == nullptr) {
    profiles_raw->Release();
    return FAILED(result) ? result : E_FAIL;
  }
  HRESULT first_failure = S_OK;
  const auto observe = [&](HRESULT hr) {
    if (FAILED(hr) && SUCCEEDED(first_failure))
      first_failure = hr;
  };
  observe(category_raw->UnregisterCategory(CLSID_FusionTsfTextService, GUID_TFCAT_TIP_KEYBOARD,
                                           CLSID_FusionTsfTextService));
  observe(category_raw->UnregisterCategory(
      CLSID_FusionTsfTextService, GUID_TFCAT_DISPLAYATTRIBUTEPROVIDER, CLSID_FusionTsfTextService));
  observe(category_raw->UnregisterCategory(CLSID_FusionTsfTextService,
                                           GUID_TFCAT_TIPCAP_IMMERSIVESUPPORT,
                                           CLSID_FusionTsfTextService));
  observe(category_raw->UnregisterCategory(CLSID_FusionTsfTextService,
                                           GUID_TFCAT_TIPCAP_SYSTRAYSUPPORT,
                                           CLSID_FusionTsfTextService));
  // Service-wide removal covers old profiles even for unloaded layouts.
  observe(profiles_raw->Unregister(CLSID_FusionTsfTextService));
  category_raw->Release();
  profiles_raw->Release();
  observe(deps.delete_com());
  return first_failure;
}

HRESULT RemoveLegacyProfiles(BOOL install, const wchar_t *argument) {
  if constexpr (sizeof(void *) == 4)
    return E_NOTIMPL;
  constexpr std::wstring_view prefix = L"remove-profiles:";
  std::wstring_view rest(argument ? argument : L"");
  if (install != TRUE || !rest.starts_with(prefix))
    return E_INVALIDARG;
  rest.remove_prefix(prefix.size());
  std::vector<LANGID> targets;
  std::set<LANGID> seen;
  for (;;) {
    if (rest.size() < 4)
      return E_INVALIDARG;
    unsigned value = 0;
    for (wchar_t c : rest.substr(0, 4)) {
      value *= 16;
      if (c >= L'0' && c <= L'9')
        value += c - L'0';
      else if (c >= L'a' && c <= L'f')
        value += c - L'a' + 10;
      else if (c >= L'A' && c <= L'F')
        value += c - L'A' + 10;
      else
        return E_INVALIDARG;
    }
    const auto id = static_cast<LANGID>(value);
    if (!id || id == kFusionLanguage || !seen.insert(id).second)
      return E_INVALIDARG;
    targets.push_back(id);
    rest.remove_prefix(4);
    if (rest.empty())
      break;
    if (rest.front() != L',')
      return E_INVALIDARG;
    rest.remove_prefix(1);
  }

  ITfInputProcessorProfiles *profiles = nullptr;
  HRESULT hr = effective_deps().create_profiles(&profiles);
  if (FAILED(hr) || !profiles)
    return FAILED(hr) ? hr : E_FAIL;
  ITfInputProcessorProfileMgr *manager = nullptr;
  hr = profiles->QueryInterface(IID_ITfInputProcessorProfileMgr,
                                reinterpret_cast<void **>(&manager));
  profiles->Release();
  if (FAILED(hr) || !manager)
    return FAILED(hr) ? hr : E_FAIL;
  HRESULT first = S_OK;
  for (auto id : targets) {
    hr = manager->UnregisterProfile(CLSID_FusionTsfTextService, id, GUID_FusionTsfProfile, 0);
    if (FAILED(hr) && SUCCEEDED(first))
      first = hr;
  }
  manager->Release();
  return first;
}

} // namespace fusion::tsf
