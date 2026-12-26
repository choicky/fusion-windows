// R76 part 1 additive registration tests.
// All TSF manager/category and registry operations go through injected fakes
// (never CoCreateInstance of a real TSF manager, never registry writes).
// Brand icon index 0 is verified read-only from built FusionTsf.dll resources.
// Never installs/registers/unregisters anything on the machine.

#include "tsf/guids.hpp"
#include "tsf/icon_resources.hpp"
#include "tsf/register.hpp"

#include <windows.h>
#include <msctf.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

using namespace fusion::tsf;

namespace {

void require(bool condition, const std::string &what) {
  if (!condition)
    throw std::runtime_error("FAIL r76 registration: " + what);
}

std::string guid_bytes(const GUID &g) {
  return std::string(reinterpret_cast<const char *>(&g), sizeof(GUID));
}

GUID make_guid(unsigned long d1, unsigned short d2, unsigned short d3,
               const unsigned char (&b)[8]) {
  return GUID{d1, d2, d3, {b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]}};
}

struct RegProfileCall {
  GUID clsid{};
  LANGID langid = 0;
  GUID profile{};
  std::wstring desc;
  ULONG cch_desc = 0;
  bool icon_file_null = true;
  std::wstring icon_file;
  ULONG cch_file = 0;
  ULONG icon_index = 999;
  std::uintptr_t hkl = 1;
  DWORD preferred_layout = 0xffffffffu;
  BOOL enabled_by_default = FALSE;
  DWORD flags = 0xffffffffu;
};

struct UnregProfileCall {
  GUID clsid{};
  LANGID langid = 0;
  GUID profile{};
  DWORD flags = 0;
};

class FakeProfileMgr final : public ITfInputProcessorProfileMgr {
public:
  std::atomic<ULONG> refs{1};
  std::vector<RegProfileCall> registered;
  bool inject_errors = false;
  std::vector<UnregProfileCall> unregistered;

  STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
    if (ppv == nullptr)
      return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfInputProcessorProfileMgr)) {
      *ppv = static_cast<ITfInputProcessorProfileMgr *>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs; }
  STDMETHODIMP_(ULONG) Release() override { return --refs; }

  STDMETHODIMP ActivateProfile(DWORD, LANGID, REFCLSID, REFGUID, HKL, DWORD) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP DeactivateProfile(DWORD, LANGID, REFCLSID, REFGUID, HKL, DWORD) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP GetProfile(DWORD, LANGID, REFCLSID, REFGUID, HKL,
                          TF_INPUTPROCESSORPROFILE *) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP EnumProfiles(LANGID, IEnumTfInputProcessorProfiles **) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP ReleaseInputProcessor(REFCLSID, DWORD) override { return E_NOTIMPL; }

  STDMETHODIMP RegisterProfile(REFCLSID rclsid, LANGID langid, REFGUID guidProfile,
                               const WCHAR *pchDesc, ULONG cchDesc,
                               const WCHAR *pchIconFile, ULONG cchFile, ULONG uIconIndex,
                               HKL hklsubstitute, DWORD dwPreferredLayout,
                               BOOL bEnabledByDefault, DWORD dwFlags) override {
    RegProfileCall c;
    c.clsid = rclsid;
    c.langid = langid;
    c.profile = guidProfile;
    c.cch_desc = cchDesc;
    if (pchDesc != nullptr)
      c.desc.assign(pchDesc, cchDesc);
    c.icon_file_null = pchIconFile == nullptr;
    if (pchIconFile != nullptr)
      c.icon_file.assign(pchIconFile, cchFile);
    c.cch_file = cchFile;
    c.icon_index = uIconIndex;
    c.hkl = reinterpret_cast<std::uintptr_t>(hklsubstitute);
    c.preferred_layout = dwPreferredLayout;
    c.enabled_by_default = bEnabledByDefault;
    c.flags = dwFlags;
    registered.push_back(c);
    return S_OK;
  }

  STDMETHODIMP UnregisterProfile(REFCLSID rclsid, LANGID langid, REFGUID guidProfile,
                                 DWORD dwFlags) override {
    unregistered.push_back(UnregProfileCall{rclsid, langid, guidProfile, dwFlags});
    if (inject_errors)
      return langid == 0x0409 ? E_ACCESSDENIED : E_FAIL;
    return S_OK;
  }

  STDMETHODIMP GetActiveProfile(REFGUID, TF_INPUTPROCESSORPROFILE *) override {
    return E_NOTIMPL;
  }
};

class FakeProfiles final : public ITfInputProcessorProfiles {
public:
  FakeProfileMgr profile_mgr; // exposed via QI like real TSF profile object
  std::atomic<ULONG> refs{1};
  int register_calls = 0;
  int unregister_calls = 0;
  GUID service_clsid{};
  std::vector<std::tuple<GUID, LANGID, GUID, BOOL>> enable_calls;

  STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
    if (ppv == nullptr)
      return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfInputProcessorProfiles)) {
      *ppv = static_cast<ITfInputProcessorProfiles *>(this);
      AddRef();
      return S_OK;
    }
    if (IsEqualIID(riid, IID_ITfInputProcessorProfileMgr)) {
      return profile_mgr.QueryInterface(riid, ppv);
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs; }
  STDMETHODIMP_(ULONG) Release() override { return --refs; }

  STDMETHODIMP Register(REFCLSID rclsid) override {
    ++register_calls;
    service_clsid = rclsid;
    return S_OK;
  }
  STDMETHODIMP Unregister(REFCLSID rclsid) override {
    ++unregister_calls;
    service_clsid = rclsid;
    return S_OK;
  }
  STDMETHODIMP AddLanguageProfile(REFCLSID, LANGID, REFGUID, const WCHAR *, ULONG,
                                  const WCHAR *, ULONG, ULONG) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP RemoveLanguageProfile(REFCLSID, LANGID, REFGUID) override { return E_NOTIMPL; }
  STDMETHODIMP EnumInputProcessorInfo(IEnumGUID **) override { return E_NOTIMPL; }
  STDMETHODIMP GetDefaultLanguageProfile(LANGID, REFGUID, CLSID *, GUID *) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP SetDefaultLanguageProfile(LANGID, REFCLSID, REFGUID) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP ActivateLanguageProfile(REFCLSID, LANGID, REFGUID) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP GetActiveLanguageProfile(REFCLSID, LANGID *, GUID *) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP GetLanguageProfileDescription(REFCLSID, LANGID, REFGUID, BSTR *) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP GetCurrentLanguage(LANGID *) override { return E_NOTIMPL; }
  STDMETHODIMP ChangeCurrentLanguage(LANGID) override { return E_NOTIMPL; }
  STDMETHODIMP GetLanguageList(LANGID **, ULONG *) override { return E_NOTIMPL; }
  STDMETHODIMP EnumLanguageProfiles(LANGID, IEnumTfLanguageProfiles **) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP EnableLanguageProfile(REFCLSID rclsid, LANGID langid, REFGUID guidProfile,
                                     BOOL fEnable) override {
    enable_calls.emplace_back(rclsid, langid, guidProfile, fEnable);
    return S_OK;
  }
  STDMETHODIMP IsEnabledLanguageProfile(REFCLSID, LANGID, REFGUID, BOOL *) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP EnableLanguageProfileByDefault(REFCLSID, LANGID, REFGUID, BOOL) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP SubstituteKeyboardLayout(REFCLSID, LANGID, REFGUID, HKL) override {
    return E_NOTIMPL;
  }
};

using CatTuple = std::tuple<std::string, std::string, std::string>;

class FakeCategoryMgr final : public ITfCategoryMgr {
public:
  std::atomic<ULONG> refs{1};
  std::vector<CatTuple> register_calls;
  std::vector<CatTuple> unregister_calls;
  std::vector<CatTuple> active; // currently registered categories in fake store
  GUID fail_category{};
  HRESULT fail_hr = S_OK;
  bool has_fail = false;

  STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
    if (ppv == nullptr)
      return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfCategoryMgr)) {
      *ppv = static_cast<ITfCategoryMgr *>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs; }
  STDMETHODIMP_(ULONG) Release() override { return --refs; }

  STDMETHODIMP RegisterCategory(REFCLSID rclsid, REFGUID rcatid, REFGUID rguid) override {
    CatTuple t(guid_bytes(rclsid), guid_bytes(rcatid), guid_bytes(rguid));
    register_calls.push_back(t);
    active.push_back(t);
    return S_OK;
  }
  STDMETHODIMP UnregisterCategory(REFCLSID rclsid, REFGUID rcatid, REFGUID rguid) override {
    CatTuple t(guid_bytes(rclsid), guid_bytes(rcatid), guid_bytes(rguid));
    unregister_calls.push_back(t);
    if (has_fail && IsEqualGUID(rcatid, fail_category))
      return fail_hr;
    for (auto it = active.begin(); it != active.end(); ++it) {
      if (*it == t) {
        active.erase(it);
        break;
      }
    }
    return S_OK;
  }
  STDMETHODIMP EnumCategoriesInItem(REFGUID, IEnumGUID **) override { return E_NOTIMPL; }
  STDMETHODIMP EnumItemsInCategory(REFGUID, IEnumGUID **) override { return E_NOTIMPL; }
  STDMETHODIMP FindClosestCategory(REFGUID, GUID *, const GUID **, ULONG) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP RegisterGUIDDescription(REFCLSID, REFGUID, const WCHAR *, ULONG) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP UnregisterGUIDDescription(REFCLSID, REFGUID) override { return E_NOTIMPL; }
  STDMETHODIMP GetGUIDDescription(REFGUID, BSTR *) override { return E_NOTIMPL; }
  STDMETHODIMP RegisterGUIDDWORD(REFCLSID, REFGUID, DWORD) override { return E_NOTIMPL; }
  STDMETHODIMP UnregisterGUIDDWORD(REFCLSID, REFGUID) override { return E_NOTIMPL; }
  STDMETHODIMP GetGUIDDWORD(REFGUID, DWORD *) override { return E_NOTIMPL; }
  STDMETHODIMP RegisterGUID(REFGUID, TfGuidAtom *) override { return E_NOTIMPL; }
  STDMETHODIMP GetGUID(TfGuidAtom, GUID *) override { return E_NOTIMPL; }
  STDMETHODIMP IsEqualTfGuidAtom(TfGuidAtom, REFGUID, BOOL *) override { return E_NOTIMPL; }
};

struct Fixture {
  FakeProfiles profiles;
  FakeCategoryMgr categories;
  unsigned profile_creations = 0;
  unsigned category_creations = 0;
  HRESULT com_result = S_OK;
  std::wstring fake_module_path = L"C:\\FakeInstallDir\\FusionTsf.dll";
  std::wstring com_path_written;
  std::wstring com_label_written;
  int write_com_calls = 0;
  int delete_com_calls = 0;
  RegistrationDeps deps;

  Fixture() {
    deps.module_path = [this](HMODULE) { return fake_module_path; };
    deps.write_com = [this](const std::wstring &path, const wchar_t *label) {
      ++write_com_calls;
      com_path_written = path;
      com_label_written = label != nullptr ? label : L"";
      return com_result;
    };
    deps.delete_com = [this]() {
      ++delete_com_calls;
      return com_result;
    };
    deps.create_profiles = [this](ITfInputProcessorProfiles **out) {
      ++profile_creations;
      *out = static_cast<ITfInputProcessorProfiles *>(&profiles);
      profiles.AddRef();
      return S_OK;
    };
    deps.create_categories = [this](ITfCategoryMgr **out) {
      ++category_creations;
      *out = static_cast<ITfCategoryMgr *>(&categories);
      categories.AddRef();
      return S_OK;
    };
    set_registration_deps_for_tests(&deps);
  }

  ~Fixture() { set_registration_deps_for_tests(nullptr); }
};

void verify_identity_and_category_guids() {
  // Exact CLSID {8B7C4A90-5E2D-4B1F-9A31-6C0F42D1E7A4} and profile {D4A1F6B2-3C58-4E77-8A90-1B5D9C06E4F1}
  const GUID want_clsid = make_guid(0x8b7c4a90, 0x5e2d, 0x4b1f,
                                    {0x9a, 0x31, 0x6c, 0x0f, 0x42, 0xd1, 0xe7, 0xa4});
  const GUID want_profile = make_guid(0xd4a1f6b2, 0x3c58, 0x4e77,
                                      {0x8a, 0x90, 0x1b, 0x5d, 0x9c, 0x06, 0xe4, 0xf1});
  require(IsEqualGUID(CLSID_FusionTsfTextService, want_clsid), "CLSID unchanged exact");
  require(IsEqualGUID(GUID_FusionTsfProfile, want_profile), "profile GUID unchanged exact");
  require(IsEqualGUID(GUID_TFCAT_TIPCAP_SYSTRAYSUPPORT,
                      make_guid(0x25504fb4, 0x7bab, 0x4bc1,
                                {0x9c, 0x69, 0xcf, 0x81, 0x89, 0x0f, 0x0e, 0xf5})),
          "SYSTRAYSUPPORT GUID exact {25504FB4-7BAB-4BC1-9C69-CF81890F0EF5}");
  require(IsEqualGUID(GUID_TFCAT_TIPCAP_IMMERSIVESUPPORT,
                      make_guid(0x13a016df, 0x560b, 0x46cd,
                                {0x94, 0x7a, 0x4c, 0x3a, 0xf1, 0xe0, 0xe3, 0x5d})),
          "IMMERSIVESUPPORT GUID exact");
  require(IsEqualGUID(GUID_TFCAT_TIP_KEYBOARD,
                      make_guid(0x34745c63, 0xb2f0, 0x4784,
                                {0x8b, 0x67, 0x5e, 0x12, 0xc8, 0x70, 0x1a, 0x31})),
          "TIP_KEYBOARD GUID exact");
}

void test_x86_class_only() {
  verify_identity_and_category_guids();
  Fixture f;
  auto module = reinterpret_cast<HMODULE>(1);
  require(RegisterServer(module) == S_OK && f.write_com_calls == 1 &&
              f.com_path_written == f.fake_module_path && f.com_label_written == L"Fusion 输入法",
          "x86 registers its own class and module path");
  require(UnregisterServer() == S_OK && f.delete_com_calls == 1, "x86 removes its class");
  f.com_result = E_ACCESSDENIED;
  require(RegisterServer(module) == E_ACCESSDENIED && UnregisterServer() == E_ACCESSDENIED,
          "x86 reports both COM failures");
  require(RemoveLegacyProfiles(TRUE, L"remove-profiles:0409") == E_NOTIMPL,
          "x86 cannot remove a shared profile via DllInstall");
  require(f.write_com_calls == 2 && f.delete_com_calls == 2 && !f.profile_creations &&
              !f.category_creations,
          "x86 never creates either TSF manager");
}

void test_exact_labels_brand_and_categories() {
  verify_identity_and_category_guids();
  Fixture f;
  require(RegisterServer(reinterpret_cast<HMODULE>(1)) == S_OK, "RegisterServer S_OK");

  require(f.write_com_calls == 1 && f.com_path_written == f.fake_module_path,
          "COM InprocServer32 path written once with module DLL path");
  require(f.com_label_written == L"Fusion 输入法", "COM class default label is Fusion 输入法");
  require(std::wcscmp(kFusionProductLabel, L"Fusion 输入法") == 0 &&
              std::wcslen(kFusionProductLabel) == 10,
          "exact product label string and length");
  require(f.profiles.register_calls == 1 &&
              IsEqualGUID(f.profiles.service_clsid, CLSID_FusionTsfTextService),
          "service Register called once with unchanged CLSID");

  const auto &rp = f.profiles.profile_mgr.registered;
  require(rp.size() == 1 && f.profiles.enable_calls.size() == 1, "register and enable once");
  for (std::size_t i = 0; i < rp.size(); ++i) {
    const auto &c = rp[i];
    require(c.langid == 0x0804, "only Chinese (Simplified)");
    require(IsEqualGUID(c.clsid, CLSID_FusionTsfTextService) &&
                IsEqualGUID(c.profile, GUID_FusionTsfProfile),
            "profile identity GUID pair unchanged");
    require(c.desc == L"Fusion 输入法" && c.cch_desc == 10,
            "profile description exact L\"Fusion 输入法\" and cchDesc");
    require(!c.icon_file_null && c.icon_file == f.fake_module_path &&
                c.cch_file == f.fake_module_path.size(),
            "RegisterProfile gets installed DLL path and exact cchFile");
    require(c.icon_index == 0, "brand icon index 0 passed to RegisterProfile");
    require(c.hkl == 0 && c.preferred_layout == 0 && c.enabled_by_default == TRUE && c.flags == 0,
            "other RegisterProfile parameters preserved");
    const auto &en = f.profiles.enable_calls[i];
    require(std::get<1>(en) == c.langid && std::get<3>(en) == TRUE &&
                IsEqualGUID(std::get<0>(en), CLSID_FusionTsfTextService) &&
                IsEqualGUID(std::get<2>(en), GUID_FusionTsfProfile),
            "EnableLanguageProfile preserved for each language");
  }

  // Categories: existing 3 kept + SYSTRAYSUPPORT added; no secure-mode or other caps.
  const auto &rc = f.categories.register_calls;
  require(rc.size() == 4, "exactly 4 categories registered");
  const std::vector<GUID> expected_cats = {
      GUID_TFCAT_TIP_KEYBOARD, GUID_TFCAT_DISPLAYATTRIBUTEPROVIDER,
      GUID_TFCAT_TIPCAP_IMMERSIVESUPPORT, GUID_TFCAT_TIPCAP_SYSTRAYSUPPORT};
  for (const GUID &g : expected_cats) {
    const CatTuple t(guid_bytes(CLSID_FusionTsfTextService), guid_bytes(g),
                     guid_bytes(CLSID_FusionTsfTextService));
    require(std::find(rc.begin(), rc.end(), t) != rc.end(), "expected category present");
  }
  const GUID forbidden = GUID_TFCAT_TIPCAP_SECUREMODE;
  const CatTuple forbidden_t(guid_bytes(CLSID_FusionTsfTextService), guid_bytes(forbidden),
                             guid_bytes(CLSID_FusionTsfTextService));
  require(std::find(rc.begin(), rc.end(), forbidden_t) == rc.end(),
          "no secure-mode capability category taken");

  require(f.profiles.refs.load() == 1 && f.profiles.profile_mgr.refs.load() == 1 &&
              f.categories.refs.load() == 1,
          "COM references balanced after RegisterServer");
  std::cout << "PASS r76 registration exact labels, brand icon path/index, categories and GUIDs\n";
}

void test_targeted_cleanup() {
  Fixture f;
  require(RemoveLegacyProfiles(FALSE, L"remove-profiles:0409") == E_INVALIDARG &&
              RemoveLegacyProfiles(TRUE, nullptr) == E_INVALIDARG, "reject other DllInstall uses");
  for (auto arg : {L"", L"0409", L"remove-profiles:", L"remove-profiles:0409,0804",
                   L"remove-profiles:0000", L"remove-profiles:040A,040a", L"remove-profiles:0409,",
                   L"remove-profiles:0409,,0404", L"remove-profiles: 409", L"remove-profiles:+409",
                   L"remove-profiles:00409", L"remove-profiles:0x09", L"remove-profiles:409",
                   L"remove-profiles:040G", L"remove-profiles:0409 "})
    require(RemoveLegacyProfiles(TRUE, arg) == E_INVALIDARG, "strict target grammar");
  require(f.profile_creations == 0, "reject entire request before TSF");
  auto &mgr = f.profiles.profile_mgr;
  require(RemoveLegacyProfiles(TRUE, L"remove-profiles:040a") == S_OK, "single legacy profile");
  mgr.inject_errors = true;
  require(RemoveLegacyProfiles(TRUE, L"remove-profiles:0409,0404") == E_ACCESSDENIED,
          "first failure wins");
  const auto &calls = mgr.unregistered;
  require(calls.size() == 3 && calls[0].langid == 0x040a && calls[1].langid == 0x0409 &&
              calls[2].langid == 0x0404, "continue after failure");
  for (const auto &call : calls)
    require(call.flags == 0 && IsEqualGUID(call.clsid, CLSID_FusionTsfTextService) &&
                IsEqualGUID(call.profile, GUID_FusionTsfProfile), "exact pair only");
  require(!f.write_com_calls && !f.delete_com_calls && !f.profiles.register_calls &&
              !f.profiles.unregister_calls && f.categories.unregister_calls.empty() &&
              f.categories.register_calls.empty() && f.profiles.enable_calls.empty() &&
              mgr.registered.empty(), "no unrelated registration calls");
}

void test_symmetric_category_removal() {
  Fixture f;
  require(RegisterServer(reinterpret_cast<HMODULE>(1)) == S_OK, "register before unregister");
  require(f.categories.active.size() == 4, "4 categories active in fake store");

  require(UnregisterServer() == S_OK, "UnregisterServer S_OK");
  require(f.categories.active.empty(), "all categories removed from fake store");
  std::vector<CatTuple> reg_sorted = f.categories.register_calls;
  std::vector<CatTuple> unreg_sorted = f.categories.unregister_calls;
  std::sort(reg_sorted.begin(), reg_sorted.end());
  std::sort(unreg_sorted.begin(), unreg_sorted.end());
  require(reg_sorted == unreg_sorted,
          "symmetric UnregisterCategory multiset matches RegisterCategory multiset");

  require(f.profiles.profile_mgr.unregistered.empty(), "service-wide removal needs no layout list");
  require(f.profiles.unregister_calls == 1 && f.delete_com_calls == 1,
          "service unregister and COM key removal each called once");
  require(f.profiles.refs.load() == 1 && f.profiles.profile_mgr.refs.load() == 1 &&
              f.categories.refs.load() == 1,
          "COM references balanced after UnregisterServer");

  // Failure in removing SYSTRAYSUPPORT does not prevent remaining cleanup, but is reported.
  Fixture f2;
  require(RegisterServer(reinterpret_cast<HMODULE>(1)) == S_OK, "f2 registered");
  f2.categories.has_fail = true;
  f2.categories.fail_category = GUID_TFCAT_TIPCAP_SYSTRAYSUPPORT;
  f2.categories.fail_hr = E_FAIL;
  require(FAILED(UnregisterServer()), "category removal failure reported to caller");
  require(f2.categories.active.size() == 1, "only failing category remained in fake store");
  require(f2.profiles.unregister_calls == 1 && f2.delete_com_calls == 1,
          "remaining unregister steps still completed");
  std::cout << "PASS r76 registration symmetric category removal and failure reporting\n";
}

// Read all 32bpp pixels from an HICON via fresh bitmap copies from GetIconInfo.
std::vector<unsigned int> read_icon_pixels(HICON icon, int &w, int &h, int &bpp) {
  ICONINFO info{};
  require(GetIconInfo(icon, &info) != FALSE, "GetIconInfo succeeds");
  w = 0;
  h = 0;
  bpp = 0;
  if (info.hbmColor != nullptr) {
    BITMAP bm{};
    GetObjectW(info.hbmColor, sizeof(bm), &bm);
    w = bm.bmWidth;
    h = bm.bmHeight;
    bpp = bm.bmBitsPixel;
  }
  std::vector<unsigned int> pixels;
  HDC dc = CreateCompatibleDC(nullptr);
  if (info.hbmColor != nullptr && dc != nullptr && w > 0 && h > 0) {
    pixels.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    if (GetDIBits(dc, info.hbmColor, 0, static_cast<UINT>(h), pixels.data(), &bmi,
                  DIB_RGB_COLORS) != h)
      pixels.clear();
  }
  if (dc != nullptr)
    DeleteDC(dc);
  if (info.hbmColor != nullptr)
    DeleteObject(info.hbmColor);
  if (info.hbmMask != nullptr)
    DeleteObject(info.hbmMask);
  return pixels;
}

void test_brand_icon_index_zero_in_real_dll() {
  const std::string narrow(FUSION_TSF_DLL_PATH);
  const std::wstring wide_path(narrow.begin(), narrow.end());

  HMODULE module = LoadLibraryExW(wide_path.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);
  require(module != nullptr, "built FusionTsf.dll loads as DATAFILE");
  require(IDI_FUSION_BRAND == 1001, "IDI_FUSION_BRAND numeric id 1001");

  const DWORD user_before = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
  const int sizes[] = {16, 20, 24, 28, 32, 40, 48};
  for (int size : sizes) {
    // uIconIndex=0 in RegisterProfile resolves by shell icon position. Prove that
    // shell position 0 is pixel-identical to the IDI_FUSION_BRAND group resource.
    HICON icon = nullptr;
    UINT image_id = 0;
    const UINT extracted =
        PrivateExtractIconsW(wide_path.c_str(), 0, size, size, &icon, &image_id, 1, 0);
    require(extracted == 1 && icon != nullptr, "PrivateExtractIconsW at icon index 0 succeeds");
    HICON ref = static_cast<HICON>(
        LoadImageW(module, MAKEINTRESOURCEW(IDI_FUSION_BRAND), IMAGE_ICON, size, size, 0));
    require(ref != nullptr, "brand resource IDI_FUSION_BRAND loads directly");
    int w = 0, h = 0, bpp = 0, rw = 0, rh = 0, rbpp = 0;
    const auto px = read_icon_pixels(icon, w, h, bpp);
    const auto ref_px = read_icon_pixels(ref, rw, rh, rbpp);
    require(w == size && h == size, "brand icon exact requested pixel size from index 0");
    require(bpp == 32, "brand icon bitmap is 32bpp BGRA");
    require(px == ref_px, "icon index 0 pixels identical to IDI_FUSION_BRAND group");

    int dark = 0, bright = 0;
    for (unsigned int p : px) {
      const int r = static_cast<int>((p >> 16) & 0xffu);
      const int g = static_cast<int>((p >> 8) & 0xffu);
      const int b = static_cast<int>(p & 0xffu);
      const int lum = (r * 299 + g * 587 + b * 114) / 1000;
      if (lum < 60)
        ++dark;
      if (lum > 220)
        ++bright;
    }
    require(dark > 10 && bright > 20,
            "brand icon index 0 shows dark brand F on light tile at each size");
    DestroyIcon(icon);
    DestroyIcon(ref);
  }
  // Index 1 is a different (mode) icon group, confirming index 0 is specifically brand.
  HICON idx0 = nullptr, idx1 = nullptr;
  UINT tmp0 = 0, tmp1 = 0;
  require(PrivateExtractIconsW(wide_path.c_str(), 0, 16, 16, &idx0, &tmp0, 1, 0) == 1 &&
              PrivateExtractIconsW(wide_path.c_str(), 1, 16, 16, &idx1, &tmp1, 1, 0) == 1,
          "extract index 0 and index 1 icons");
  int a_w = 0, a_h = 0, a_bpp = 0, b_w = 0, b_h = 0, b_bpp = 0;
  const bool distinct =
      read_icon_pixels(idx0, a_w, a_h, a_bpp) != read_icon_pixels(idx1, b_w, b_h, b_bpp);
  require(distinct, "icon index 0 brand is distinct from icon index 1");
  DestroyIcon(idx0);
  DestroyIcon(idx1);
  FreeLibrary(module);

  const DWORD user_after = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
  require(user_after == user_before, "no USER handle leak across index-0 brand icon extractions");

  std::cout << "PASS r76 brand icon lookup at index 0: 16/20/24/28/32/40/48 px 32bpp F in FusionTsf.dll\n";
}

} // namespace

int main() {
  try {
    if constexpr (sizeof(void *) == 4) {
      test_x86_class_only();
    } else {
      test_exact_labels_brand_and_categories();
      test_targeted_cleanup();
      test_symmetric_category_removal();
    }
    test_brand_icon_index_zero_in_real_dll();
    std::cout << "PASS r76_registration\n";
    return 0;
  } catch (const std::exception &e) {
    set_registration_deps_for_tests(nullptr);
    std::cerr << e.what() << "\n";
    return 1;
  }
}
