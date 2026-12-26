// R76 language-bar item and lifetime tests (Display acceptance).
// Injected ITfLangBarItemMgr / ITfLangBarItemSink / icon factory seams, plus
// read-only icon resource loads from the built FusionTsf.dll (LOAD_LIBRARY_AS_DATAFILE).
// Never registers anything, never touches a real TSF manager, installed tray/Host,
// or registry. Always runs (never skips).

#include "tsf/guids.hpp"
#include "tsf/input_indicator.hpp"

#include <windows.h>

#include <ctffunc.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <fstream>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace fusion::tsf;

namespace {

void require(bool condition, const std::string &what) {
  if (!condition)
    throw std::runtime_error("FAIL r76 indicator item: " + what);
}

constexpr std::uint8_t kInactive = 1;
constexpr std::uint8_t kShuangpin = 2;
constexpr std::uint8_t kPinyin = 3;

IndicatorDisplayInput input_for(std::uint8_t mode) {
  IndicatorDisplayInput in;
  in.fusion_active = true;
  in.keyboard_open = true;
  in.host_link_established = true;
  in.context_present = true;
  in.mode = mode;
  return in;
}

IndicatorGlyph glyph_now(InputIndicatorController &c, const IndicatorDisplayInput &in) {
  c.project(in);
  return c.current_glyph();
}

class FakeSink final : public ITfLangBarItemSink {
public:
  std::atomic<ULONG> refs{1};
  int update_calls = 0;
  int max_depth = 0;
  DWORD last_flags = 0;
  HRESULT next_hr = S_OK;
  std::vector<DWORD> flags_log;
  std::function<void(DWORD)> hook;

  STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
    if (ppv == nullptr)
      return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfLangBarItemSink)) {
      *ppv = static_cast<ITfLangBarItemSink *>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs; }
  STDMETHODIMP_(ULONG) Release() override { return --refs; }

  STDMETHODIMP OnUpdate(DWORD dwFlags) override {
    ++update_calls;
    last_flags = dwFlags;
    flags_log.push_back(dwFlags);
    ++depth_now_;
    if (depth_now_ > max_depth)
      max_depth = depth_now_;
    const HRESULT hr = next_hr;
    if (hook)
      hook(dwFlags);
    --depth_now_;
    return hr;
  }

private:
  int depth_now_ = 0;
};

class FakeLangBarMgr final : public ITfLangBarItemMgr {
public:
  std::atomic<ULONG> refs{1};
  FakeSink *shell_sink = nullptr; // test-owned sink the fake shell advises
  int add_calls = 0;
  int remove_calls = 0;
  int advise_calls = 0;
  int unadvise_calls = 0;
  int partial_rollback_removes = 0;
  HRESULT add_hr = S_OK;
  HRESULT remove_hr = S_OK;
  bool partial_on_fail = false; // advise a sink before failing AddItem
  bool unadvise_on_remove = true;
  bool initial_queries_succeeded = false;
  bool item_added = false;
  DWORD cookie() const { return cookie_; }
  ITfSource *source_ptr() const { return source_.get(); }

  // Simulates shell dropping its sink advisement outside RemoveItem.
  void shell_disconnect_sink() {
    if (source_ && cookie_ != 0) {
      source_->UnadviseSink(cookie_);
      ++unadvise_calls;
      cookie_ = 0;
    }
  }

  // Test-driven shell re-advice (same item, new cookie/sink).
  HRESULT shell_readvise_sink(ITfLangBarItemSink *sink, DWORD *out_cookie) {
    if (!source_ || sink == nullptr)
      return E_FAIL;
    const HRESULT hr = source_->AdviseSink(IID_ITfLangBarItemSink,
                                           static_cast<IUnknown *>(sink), &cookie_);
    if (SUCCEEDED(hr)) {
      ++advise_calls;
      if (out_cookie != nullptr)
        *out_cookie = cookie_;
    }
    return hr;
  }

  STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
    if (ppv == nullptr)
      return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfLangBarItemMgr)) {
      *ppv = static_cast<ITfLangBarItemMgr *>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs; }
  STDMETHODIMP_(ULONG) Release() override { return --refs; }

  STDMETHODIMP EnumItems(IEnumTfLangBarItems **ppEnum) override {
    (void)ppEnum;
    return E_NOTIMPL;
  }
  STDMETHODIMP GetItem(REFGUID rguid, ITfLangBarItem **ppItem) override {
    (void)rguid;
    if (ppItem != nullptr)
      *ppItem = nullptr;
    return E_NOTIMPL;
  }

  STDMETHODIMP AddItem(ITfLangBarItem *punk) override {
    ++add_calls;
    TF_LANGBARITEMINFO info{};
    DWORD status = ~0u;
    if (!punk || FAILED(punk->GetInfo(&info)) || FAILED(punk->GetStatus(&status)) ||
        info.dwStyle != (TF_LBI_STYLE_BTN_BUTTON | TF_LBI_STYLE_SHOWNINTRAY) || status != 0) {
      std::cerr << "AddItem style=" << info.dwStyle << " status=" << status << "\n";
      return E_FAIL;
    }
    if (FAILED(add_hr)) {
      if (partial_on_fail && punk != nullptr)
        advise_item(punk);
      return add_hr;
    }
    if (punk == nullptr)
      return E_POINTER;
    if (item_added)
      return S_OK; // shell keeps one instance; controller must not double-add
    item_added = true;
    item_ptr = qi<ITfLangBarItem>(punk, IID_ITfLangBarItem);
    advise_item(punk);

    // Like real TSF, read initial icon and text synchronously during AddItem.
    ComRef<ITfLangBarItemButton> btn =
        qi<ITfLangBarItemButton>(punk, IID_ITfLangBarItemButton);
    initial_queries_succeeded = false;
    if (btn) {
      HICON icon = nullptr;
      const HRESULT ibr = btn->GetIcon(&icon);
      BSTR text = nullptr;
      const HRESULT tbr = btn->GetText(&text);
      initial_queries_succeeded =
          SUCCEEDED(ibr) && icon != nullptr && SUCCEEDED(tbr) && text != nullptr &&
          *text != L'\0';
      if (icon != nullptr)
        DestroyIcon(icon);
      if (text != nullptr)
        SysFreeString(text);
    }
    return S_OK;
  }

  STDMETHODIMP RemoveItem(ITfLangBarItem *punk) override {
    (void)punk;
    ++remove_calls;
    if (!item_added) {
      ++partial_rollback_removes;
      if (SUCCEEDED(remove_hr)) {
        // Partial-startup cleanup drops any sink advisement created by a failed AddItem.
        shell_disconnect_sink();
        source_.reset();
        item_ptr.reset();
      }
      return remove_hr;
    }
    if (unadvise_on_remove)
      shell_disconnect_sink();
    source_.reset();
    item_ptr.reset();
    item_added = false;
    return remove_hr;
  }

  STDMETHODIMP AdviseItemSink(ITfLangBarItemSink *punk, DWORD *pdwCookie,
                             REFGUID rguidItem) override {
    (void)punk;
    (void)rguidItem;
    if (pdwCookie != nullptr)
      *pdwCookie = 0;
    return E_NOTIMPL;
  }
  STDMETHODIMP UnadviseItemSink(DWORD dwCookie) override {
    (void)dwCookie;
    return E_NOTIMPL;
  }
  STDMETHODIMP GetItemFloatingRect(DWORD dwThreadId, REFGUID rguid, RECT *prc) override {
    (void)dwThreadId;
    (void)rguid;
    (void)prc;
    return E_NOTIMPL;
  }
  STDMETHODIMP GetItemsStatus(ULONG ulCount, const GUID *prgguid, DWORD *pdwStatus) override {
    (void)ulCount;
    (void)prgguid;
    (void)pdwStatus;
    return E_NOTIMPL;
  }
  STDMETHODIMP GetItemNum(ULONG *pulCount) override {
    if (pulCount != nullptr)
      *pulCount = 0;
    return E_NOTIMPL;
  }
  STDMETHODIMP GetItems(ULONG ulCount, ITfLangBarItem **ppItem,
                        TF_LANGBARITEMINFO *pInfo, DWORD *pdwStatus,
                        ULONG *pcFetched) override {
    (void)ulCount;
    (void)ppItem;
    (void)pInfo;
    (void)pdwStatus;
    if (pcFetched != nullptr)
      *pcFetched = 0;
    return E_NOTIMPL;
  }
  STDMETHODIMP AdviseItemsSink(ULONG ulCount, ITfLangBarItemSink **ppunk,
                               const GUID *pguidItem, DWORD *pdwCookie) override {
    (void)ulCount;
    (void)ppunk;
    (void)pguidItem;
    (void)pdwCookie;
    return E_NOTIMPL;
  }
  STDMETHODIMP UnadviseItemsSink(ULONG ulCount, DWORD *pdwCookies) override {
    (void)ulCount;
    (void)pdwCookies;
    return E_NOTIMPL;
  }

private:
  void advise_item(ITfLangBarItem *punk) {
    if (shell_sink == nullptr || source_)
      return;
    source_ = qi<ITfSource>(punk, IID_ITfSource);
    if (source_) {
      cookie_ = 0;
      if (SUCCEEDED(source_->AdviseSink(IID_ITfLangBarItemSink,
                                       static_cast<IUnknown *>(shell_sink), &cookie_))) {
        ++advise_calls;
      }
    }
  }

  ComRef<ITfSource> source_;
  ComRef<ITfLangBarItem> item_ptr;
  DWORD cookie_ = 0;
};

std::wstring item_text(ITfLangBarItemButton &item) {
  BSTR b = nullptr;
  const HRESULT hr = item.GetText(&b);
  require(SUCCEEDED(hr) && b != nullptr, "GetText S_OK non-null BSTR");
  std::wstring s(b);
  SysFreeString(b);
  return s;
}

std::wstring item_tooltip(ITfLangBarItemButton &item) {
  BSTR b = nullptr;
  const HRESULT hr = item.GetTooltipString(&b);
  require(SUCCEEDED(hr) && b != nullptr, "GetTooltipString S_OK non-null BSTR");
  std::wstring s(b);
  SysFreeString(b);
  return s;
}

// Reads all 32bpp BGRA pixels from an HICON (top-down rows).
std::vector<unsigned int> icon_pixels(HICON icon, int &w, int &h) {
  ICONINFO info{};
  require(GetIconInfo(icon, &info) != FALSE, "GetIconInfo succeeds");
  w = 0;
  h = 0;
  HBITMAP color = info.hbmColor;
  if (color != nullptr) {
    BITMAP bm{};
    GetObjectW(color, sizeof(bm), &bm);
    w = bm.bmWidth;
    h = bm.bmHeight;
  }
  std::vector<unsigned int> pixels;
  HDC dc = CreateCompatibleDC(nullptr);
  if (color != nullptr && dc != nullptr && w > 0 && h > 0) {
    pixels.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    const int rows =
        GetDIBits(dc, color, 0, static_cast<UINT>(h), pixels.data(), &bmi, DIB_RGB_COLORS);
    if (rows != h)
      pixels.clear();
  }
  if (dc != nullptr)
    DeleteDC(dc);
  if (info.hbmColor != nullptr)
    DeleteObject(info.hbmColor);
  if (info.hbmMask != nullptr)
    DeleteObject(info.hbmMask);
  require(!pixels.empty(), "icon has readable 32bpp pixel buffer");
  return pixels;
}

bool pixels_equal_rgb(unsigned int bgra, COLORREF color) {
  const int b = static_cast<int>(bgra & 0xffu);
  const int g = static_cast<int>((bgra >> 8) & 0xffu);
  const int r = static_cast<int>((bgra >> 16) & 0xffu);
  return r == GetRValue(color) && g == GetGValue(color) && b == GetBValue(color);
}

HMODULE load_test_dll() {
  const std::string narrow(FUSION_TSF_DLL_PATH);
  const std::wstring wide(narrow.begin(), narrow.end());
  HMODULE module = LoadLibraryExW(wide.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);
  require(module != nullptr, "FusionTsf.dll loads as DATAFILE for embedded icon reads");
  return module;
}

void test_embedded_icons_dpi_and_hc() {
  HMODULE module = load_test_dll();
  auto factory = make_indicator_resource_icon_factory(module);
  IndicatorEnvironment env;
  env.high_contrast = false;

  const IndicatorGlyph glyphs[] = {IndicatorGlyph::BrandOnly, IndicatorGlyph::Shuangpin,
                                   IndicatorGlyph::Pinyin, IndicatorGlyph::English};
  const int dpis[] = {96, 120, 144, 168, 192, 240, 288}; // 16, 20, 24, 28, 32, 40, 48 px
  const int expected_px[] = {16, 20, 24, 28, 32, 40, 48};
  for (std::size_t d = 0; d < std::size(dpis); ++d) {
    env.dpi = dpis[d];
    for (IndicatorGlyph g : glyphs) {
      HICON icon = factory(env, g);
      require(icon != nullptr, "embedded icon loads at every target DPI");
      int w = 0, h = 0;
      const auto normal = icon_pixels(icon, w, h);
      auto light = env;
      light.light_taskbar = true;
      HICON dark = factory(light, g);
      const auto alternate = icon_pixels(dark, w, h);
      DestroyIcon(dark);
      if (g == IndicatorGlyph::BrandOnly) {
        require(normal == alternate, "same brand on either taskbar");
      } else {
        auto check = [](const auto &pixels, COLORREF background) {
          int opaque = 0;
          for (auto pixel : pixels) {
            if ((pixel >> 24) != 255)
              continue;
            ++opaque;
            const COLORREF foreground = RGB(pixel >> 16, pixel >> 8, pixel);
            require(indicator_contrast_ratio(foreground, background) >= 4.5,
                    "opaque glyph pixels have sufficient taskbar contrast");
          }
          require(opaque > 0, "glyph contains opaque pixels");
        };
        check(normal, RGB(32, 32, 32));
        check(alternate, RGB(238, 243, 250));
      }
      require(w == expected_px[d] && h == expected_px[d],
              "icon exact size " + std::to_string(expected_px[d]));
      DestroyIcon(icon);
    }
  }

  // All four families are visually distinct resources (mapping not aliased).
  env.dpi = 96;
  std::vector<std::vector<unsigned int>> family_pixels;
  for (IndicatorGlyph g : glyphs) {
    HICON icon = factory(env, g);
    int w = 0, h = 0;
    family_pixels.push_back(icon_pixels(icon, w, h));
    DestroyIcon(icon);
  }
  for (std::size_t i = 0; i < family_pixels.size(); ++i) {
    for (std::size_t j = i + 1; j < family_pixels.size(); ++j)
      require(family_pixels[i] != family_pixels[j], "four icon families distinct");
  }

  // Independent caller-owned HICON handles: two calls produce distinct handles,
  // both valid until individually DestroyIcon'd.
  HICON first = factory(env, IndicatorGlyph::Pinyin);
  HICON second = factory(env, IndicatorGlyph::Pinyin);
  require(first != nullptr && second != nullptr && first != second,
          "two icon requests return distinct owned handles");
  DestroyIcon(first);
  int w = 0, h = 0;
  (void)icon_pixels(second, w, h); // second still valid after destroying first
  DestroyIcon(second);

  // High Contrast dynamic glyphs use exact system foreground/background.
  const std::pair<COLORREF, COLORREF> polarities[] = {
      {RGB(255, 255, 255), RGB(0, 0, 0)},
      {RGB(0, 0, 0), RGB(255, 255, 255)},
      {RGB(255, 255, 0), RGB(0, 0, 0)}};
  for (const auto &polarity : polarities) {
    IndicatorEnvironment hc;
    hc.high_contrast = true;
    hc.foreground = polarity.first;
    hc.background = polarity.second;
    hc.dpi = 96;
    for (IndicatorGlyph g : {IndicatorGlyph::Shuangpin, IndicatorGlyph::Pinyin,
                             IndicatorGlyph::English}) {
      HICON icon = factory(hc, g);
      require(icon != nullptr, "HC dynamic icon created");
      std::vector<unsigned int> px = icon_pixels(icon, w, h);
      require(pixels_equal_rgb(px[0], hc.background),
              "HC icon background pixel equals system background");
      int fg_exact = 0, fg_side = 0;
      const int fg_sum = GetRValue(hc.foreground) + GetGValue(hc.foreground) +
                         GetBValue(hc.foreground);
      const int bg_sum = GetRValue(hc.background) + GetGValue(hc.background) +
                         GetBValue(hc.background);
      for (unsigned int p : px) {
        if (pixels_equal_rgb(p, hc.foreground))
          ++fg_exact;
        const int s = static_cast<int>(p & 0xffu) + static_cast<int>((p >> 8) & 0xffu) +
                      static_cast<int>((p >> 16) & 0xffu);
        if (std::abs(s - fg_sum) < std::abs(s - bg_sum))
          ++fg_side;
      }
      require(fg_exact >= 1, "HC icon has exact system foreground glyph pixels");
      require(fg_side >= 15, "HC icon has glyph body rendered in system foreground tones");
      DestroyIcon(icon);
    }
  }

  // Static monochrome brand is identical in both HC polarities and high contrast.
  {
    IndicatorEnvironment hc_dark, hc_light;
    hc_dark.high_contrast = true;
    hc_dark.foreground = RGB(255, 255, 255);
    hc_dark.background = RGB(0, 0, 0);
    hc_light = hc_dark;
    hc_light.foreground = RGB(0, 0, 0);
    hc_light.background = RGB(255, 255, 255);
    HICON a = factory(hc_dark, IndicatorGlyph::BrandOnly);
    HICON b = factory(hc_light, IndicatorGlyph::BrandOnly);
    require(a != nullptr && b != nullptr, "brand icons created in both HC polarities");
    std::vector<unsigned int> pa = icon_pixels(a, w, h), pb = icon_pixels(b, w, h);
    require(pa == pb, "static brand pixels identical in both HC polarities");
    double min_l = 1e9, max_l = 0.0;
    auto lum = [](unsigned int bgra) {
      auto lin = [](double c) {
        c /= 255.0;
        return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
      };
      return 0.2126 * lin((bgra >> 16) & 0xffu) + 0.7152 * lin((bgra >> 8) & 0xffu) +
             0.0722 * lin(bgra & 0xffu);
    };
    for (unsigned int p : pa) {
      if ((p >> 24) == 0xffu) {
        const double l = lum(p);
        if (l < min_l)
          min_l = l;
        if (l > max_l)
          max_l = l;
      }
    }
    const double ratio = (max_l + 0.05) / (min_l + 0.05);
    require(ratio >= 7.0, "static brand monochrome contrast verified in HC");
    require(std::abs(indicator_contrast_ratio(RGB(0, 0, 0), RGB(255, 255, 255)) - 21.0) < 0.01,
            "contrast helper sanity");
    DestroyIcon(a);
    DestroyIcon(b);
  }

  FreeLibrary(module);
  std::cout << "PASS r76 embedded icons, DPI sizes, HC system colors and brand contrast\n";
}

void test_item_contract_and_notifications() {
  FakeSink sink;
  FakeLangBarMgr mgr;
  mgr.shell_sink = &sink;

  IndicatorEnvironment env;
  env.high_contrast = false;
  env.dpi = 96;
  InputIndicatorDeps deps;
  deps.environment = [&env] { return env; };
  HMODULE dll = load_test_dll();
  deps.icons = make_indicator_resource_icon_factory(dll);

  InputIndicatorController controller(deps);
  require(!controller.active() && !controller.item_mounted(), "initially inactive");

  require(controller.activate(&mgr), "controller activate mounts item");
  require(controller.active() && controller.item_mounted(), "active and mounted");
  require(mgr.add_calls == 1 && mgr.item_added, "AddItem called once on activate");
  require(mgr.advise_calls == 1 && sink.refs.load() >= 2, "shell sink advised on item");
  require(mgr.initial_queries_succeeded, "shell read initial icon and accessible text in AddItem");
  require(controller.notification_count() == 0, "no redundant OnUpdate right after AddItem");

  ITfLangBarItemButton *item = controller.item_com();
  require(item != nullptr, "item COM accessible for test");

  TF_LANGBARITEMINFO info{};
  require(SUCCEEDED(item->GetInfo(&info)), "GetInfo S_OK");
  require(info.guidItem.Data1 == 0x2c77a81eu && info.guidItem.Data2 == 0x41ccu &&
              info.guidItem.Data3 == 0x4178u && info.guidItem.Data4[0] == 0xa3u &&
              info.guidItem.Data4[1] == 0xa7u && info.guidItem.Data4[2] == 0x5fu &&
              info.guidItem.Data4[3] == 0x8au && info.guidItem.Data4[4] == 0x98u &&
              info.guidItem.Data4[5] == 0x75u && info.guidItem.Data4[6] == 0x68u &&
              info.guidItem.Data4[7] == 0xe6u,
          "guidItem exact UUID is {2C77A81E-41CC-4178-A3A7-5F8A987568E6}");
  require(IsEqualGUID(info.clsidService, CLSID_FusionTsfTextService), "clsidService is Fusion CLSID");
  require(info.dwStyle == (TF_LBI_STYLE_BTN_BUTTON | TF_LBI_STYLE_SHOWNINTRAY), "icon style");
  require(std::wcscmp(info.szDescription, L"Fusion 输入法") == 0, "brand description text");
  DWORD status = 0xff;
  require(SUCCEEDED(item->GetStatus(&status)) && status == 0u, "GetStatus visible while mounted");

  HICON i1 = nullptr, i2 = nullptr;
  require(SUCCEEDED(item->GetIcon(&i1)) && SUCCEEDED(item->GetIcon(&i2)) && i1 != nullptr &&
              i2 != nullptr && i1 != i2,
          "item GetIcon returns distinct independent handles");
  DestroyIcon(i1);
  DestroyIcon(i2);

  // Inert click and menu callbacks: S_OK and zero side effects.
  const std::wstring text_before = item_text(*item);
  POINT pt{10, 20};
  RECT rc{0, 0, 16, 16};
  for (TfLBIClick click : {TF_LBI_CLK_LEFT, TF_LBI_CLK_RIGHT}) {
    require(SUCCEEDED(item->OnClick(click, pt, &rc)), "OnClick S_OK");
    require(SUCCEEDED(item->OnClick(click, pt, nullptr)), "OnClick null rect S_OK");
  }
  require(SUCCEEDED(item->InitMenu(nullptr)), "InitMenu S_OK");
  require(SUCCEEDED(item->OnMenuSelect(0)) && SUCCEEDED(item->OnMenuSelect(42)),
          "OnMenuSelect S_OK");
  require(SUCCEEDED(item->Show(TRUE)) && SUCCEEDED(item->Show(FALSE)), "Show S_OK");
  require(controller.notification_count() == 0, "clicks/menus produce zero notifications");
  require(item_text(*item) == text_before, "clicks/menus do not alter state");

  require(glyph_now(controller, input_for(kPinyin)) == IndicatorGlyph::Pinyin, "project pinyin");
  require(controller.notification_count() == 1, "one OnUpdate per real change");
  require(sink.update_calls == 1 &&
              sink.last_flags == (TF_LBI_ICON | TF_LBI_TEXT | TF_LBI_TOOLTIP),
          "glyph change notifies icon+text+tooltip once");
  require(item_text(*item) == L"Fusion 输入法（拼）" && item_tooltip(*item) == item_text(*item),
          "pinyin accessible text and tooltip");

  for (int i = 0; i < 20; ++i)
    controller.project(input_for(kPinyin));
  require(controller.notification_count() == 1, "identical state gives zero OnUpdate");

  controller.project(input_for(kInactive));
  require(controller.notification_count() == 2, "inactive transition one notification");
  require(item_text(*item) == L"Fusion 输入法（英）", "English accessible text");

  controller.project(input_for(kShuangpin));
  require(controller.notification_count() == 3, "shuangpin transition one notification");
  require(item_text(*item) == L"Fusion 输入法（双）", "Shuangpin accessible text");

  controller.project(input_for(4)); // OtherActive -> BrandOnly
  require(controller.current_glyph() == IndicatorGlyph::BrandOnly &&
              controller.notification_count() == 4,
          "mode 4 -> BrandOnly");
  require(item_text(*item) == L"Fusion 输入法", "BrandOnly neutral accessible text");
  controller.project(input_for(37)); // reserved code 5..127 -> BrandOnly
  require(controller.notification_count() == 4, "BrandOnly -> BrandOnly across reserved codes");

  // Row 2/3/4 transitions through pure decision inputs.
  {
    auto in = input_for(kShuangpin);
    in.keyboard_open = false; // Ctrl+Space close before next key
    controller.project(in);
    require(controller.current_glyph() == IndicatorGlyph::English, "Ctrl+Space close shows 英");
    require(controller.notification_count() == 5, "close notified once");
    in.keyboard_open = true; // reopen recomputes 双 from still-valid sample
    controller.project(in);
    require(controller.current_glyph() == IndicatorGlyph::Shuangpin, "reopen recomputes 双");
    require(controller.notification_count() == 6, "reopen notified once");

    in.host_link_established = false; // link lost
    controller.project(in);
    require(controller.current_glyph() == IndicatorGlyph::English, "link lost shows 英");
    in.host_link_established = true;
    controller.project(in);
    require(controller.current_glyph() == IndicatorGlyph::Shuangpin, "link resume recomputes 双");

    in.sensitive_scope = true;
    controller.project(in);
    require(controller.current_glyph() == IndicatorGlyph::English, "sensitive block shows 英");
    in.sensitive_scope = false;
    controller.project(in);
    require(controller.current_glyph() == IndicatorGlyph::Shuangpin, "unblocked recomputes 双");

    in.keyboard_disabled = true;
    controller.project(in);
    require(controller.current_glyph() == IndicatorGlyph::English, "disabled block shows 英");
    in.keyboard_disabled = false;
    in.empty_context = true;
    controller.project(in);
    require(controller.current_glyph() == IndicatorGlyph::English, "empty context shows 英");
    in.empty_context = false;

    in.context_present = false; // missing context
    controller.project(in);
    require(controller.current_glyph() == IndicatorGlyph::English, "missing context shows 英");
    in.context_present = true;
    controller.project(in);
    require(controller.current_glyph() == IndicatorGlyph::Shuangpin, "context restored");
  }

  // Row 1: another IME / deactivated -> item withdrawn from bar (RemoveItem, never covers).
  {
    const int before_remove = mgr.remove_calls;
    auto in = input_for(kShuangpin);
    in.fusion_active = false;
    controller.project(in);
    require(controller.current_glyph() == IndicatorGlyph::Withdraw, "row 1 Withdraw glyph");
    require(!controller.item_mounted() && !mgr.item_added, "item removed from language bar");
    require(mgr.remove_calls == before_remove + 1, "RemoveItem called once on Withdraw");
    require(mgr.unadvise_calls == mgr.advise_calls, "shell unadvised on Withdraw removal");
    require(sink.refs.load() == 1, "sink reference released after Withdraw");
    DWORD st = 0;
    item->GetStatus(&st);
    require(st == 0, "withdrawal uses RemoveItem alone");
    const std::uint64_t n_before = controller.notification_count();
    for (int i = 0; i < 5; ++i)
      controller.project(in);
    require(mgr.remove_calls == before_remove + 1 && controller.notification_count() == n_before,
            "repeated Withdraw zero extra removal/notify");

    controller.project(input_for(kPinyin));
    require(controller.item_mounted() && mgr.item_added &&
                controller.current_glyph() == IndicatorGlyph::Pinyin,
            "returning to Fusion mounts item with current sample");
    require(mgr.add_calls == 2 && sink.refs.load() >= 2, "re-added and shell re-advised");
  }

  {
    const auto before = controller.notification_count();
    auto theme = [&](LSTATUS result, DWORD type, DWORD value, bool expected) {
      env.light_taskbar = light_taskbar_value(result, type, sizeof(value), value);
      require(env.light_taskbar == expected, "taskbar theme value");
      controller.project(input_for(kPinyin));
    };
    theme(ERROR_SUCCESS, REG_DWORD, 0, false);
    theme(ERROR_FILE_NOT_FOUND, REG_DWORD, 1, false);
    theme(ERROR_ACCESS_DENIED, REG_DWORD, 1, false);
    theme(ERROR_SUCCESS, REG_SZ, 1, false);
    require(controller.notification_count() == before, "default white family unchanged");
    theme(ERROR_SUCCESS, REG_DWORD, 1, true);
    theme(ERROR_SUCCESS, REG_DWORD, 1, true);
    require(controller.notification_count() == before + 1 && sink.flags_log.back() == TF_LBI_ICON,
            "one icon update on taskbar theme change");
  }

  // Theme/contrast/scale visual resource re-evaluation and next GetIcon re-eval.
  {
    const std::uint64_t n0 = controller.notification_count();
    controller.project(input_for(kPinyin)); // unchanged env -> zero notify
    require(controller.notification_count() == n0, "unchanged visual refresh zero notify");

    env.high_contrast = true; // HC turned on: icon resources change, text unchanged
    controller.project(input_for(kPinyin));
    require(controller.notification_count() == n0 + 1, "HC change notifies once");
    require(sink.flags_log.back() == TF_LBI_ICON, "HC-only rendering change flags TF_LBI_ICON only");

    controller.project(input_for(kPinyin));
    require(controller.notification_count() == n0 + 1, "repeat HC refresh zero notify");

    env.foreground = RGB(1, 2, 3); // HC polarity fg color changes rendering
    controller.project(input_for(kPinyin));
    require(controller.notification_count() == n0 + 2, "HC foreground change notifies once");
    require(sink.flags_log.back() == TF_LBI_ICON, "HC color change flags TF_LBI_ICON only");

    env.high_contrast = false;
    env.foreground = RGB(99, 88, 77); // non-HC fg change does NOT change icon/text rendering
    controller.project(input_for(kPinyin));
    require(controller.notification_count() == n0 + 3, "non-HC back to default icon notifies once");
    env.foreground = RGB(50, 50, 50); // still non-HC -> no rendering change
    controller.project(input_for(kPinyin));
    require(controller.notification_count() == n0 + 3, "non-HC system color change zero notify");

    env.dpi = 120; // scale change 16 -> 20 px
    controller.project(input_for(kPinyin));
    require(controller.notification_count() == n0 + 4, "scale/DPI change notifies once");

    // On next GetIcon request: env changes directly and GetIcon picks it up with
    // one notification and fresh icon handle at new size.
    env.dpi = 144;
    HICON h = nullptr;
    const std::uint64_t before_icon = controller.notification_count();
    require(SUCCEEDED(item->GetIcon(&h)) && h != nullptr, "GetIcon S_OK after scale change");
    int w = 0, ih = 0;
    (void)icon_pixels(h, w, ih);
    require(w == 24 && ih == 24, "GetIcon returned fresh 24px icon at 144 DPI");
    DestroyIcon(h);
    require(controller.notification_count() == before_icon + 1,
            "GetIcon re-evaluated resources and notified once for real visual change");
    require(SUCCEEDED(item->GetIcon(&h)) && h != nullptr, "next GetIcon same env S_OK");
    DestroyIcon(h);
    require(controller.notification_count() == before_icon + 1, "second GetIcon no extra notify");
  }

  // Full teardown: RemoveItem, Unadvise/break sink, release refs; late shell item calls safe.
  {
    ComRef<ITfLangBarItemButton> held(item);
    held->AddRef(); // shell holds its own reference past teardown
    controller.deactivate();
    require(!controller.active() && !controller.item_mounted(), "deactivated cleanly");
    require(!mgr.item_added && mgr.remove_calls == mgr.add_calls, "symmetric Add/Remove on teardown");
    require(mgr.unadvise_calls == mgr.advise_calls, "all sink advisements unadvised");
    require(sink.refs.load() == 1, "controller/teardown sink references released");
    require(mgr.refs.load() == 1, "manager COM reference released on teardown");
    const std::uint64_t n_after = controller.notification_count();
    controller.project(input_for(kPinyin)); // after teardown: no-op, no notify, no crash
    require(controller.notification_count() == n_after, "post-teardown project emits nothing");
    HICON late_icon = reinterpret_cast<HICON>(1);
    const HRESULT late_hr = held->GetIcon(&late_icon);
    require(FAILED(late_hr) && late_icon == nullptr, "late GetIcon after teardown safe failure");
    POINT pt2{};
    require(SUCCEEDED(held->OnClick(TF_LBI_CLK_LEFT, pt2, nullptr)), "late OnClick safe S_OK");
    held.reset();
  }
  require(controller.failure_log_count() == 0, "clean lifecycle logged zero failures");

  FreeLibrary(dll);
  std::cout << "PASS r76 item contract, notifications, Withdraw, visual re-eval, teardown\n";
}

void test_sink_disconnect_readvise_and_partial_failures() {
  HMODULE dll = load_test_dll();
  IndicatorEnvironment env;

  // (a) Sink disconnect outside RemoveItem: project produces zero notifications;
  // re-advice of a fresh sink re-syncs on next update via sink generation tracking.
  {
    FakeSink sink1, sink2;
    FakeLangBarMgr mgr;
    mgr.shell_sink = &sink1;
    InputIndicatorDeps deps;
    deps.environment = [&env] { return env; };
    deps.icons = make_indicator_resource_icon_factory(dll);
    InputIndicatorController controller(deps);
    require(controller.activate(&mgr), "activate for disconnect test");

    controller.project(input_for(kPinyin));
    require(sink1.update_calls == 1, "sink1 got initial change");

    ITfSource *src = mgr.source_ptr();
    require(src != nullptr, "fake shell holds ITfSource");
    mgr.shell_disconnect_sink(); // unadvises sink1 without RemoveItem
    require(sink1.refs.load() == 1, "sink1 ref dropped on disconnect");

    controller.project(input_for(kShuangpin)); // internal state updates, no sink
    require(sink1.update_calls == 1, "disconnected sink1 receives zero OnUpdate");

    // Shell re-advises sink2 directly on the still-mounted item.
    DWORD cookie2 = 0;
    require(SUCCEEDED(mgr.shell_readvise_sink(&sink2, &cookie2)), "re-advise sink2 S_OK");
    controller.project(input_for(kShuangpin)); // same glyph, but new sink generation -> sync once
    require(sink2.update_calls == 1, "newly advised sink2 receives sync notification once");
    require(sink1.update_calls == 1, "old sink1 still untouched");
    controller.project(input_for(kShuangpin));
    require(sink2.update_calls == 1, "no redundant notify after sink2 synced");
    require(controller.failure_log_count() == 0, "disconnect/readvise clean");

    controller.deactivate();
    require(sink2.refs.load() == 1, "sink2 refs back to baseline");
  }

  // (b) Shell refuses to unadvise on RemoveItem and RemoveItem fails: controller still
  // breaks sink references itself and releases item/mgr refs safely.
  {
    FakeSink sink;
    FakeLangBarMgr mgr;
    mgr.shell_sink = &sink;
    mgr.unadvise_on_remove = false;
    mgr.remove_hr = E_FAIL;
    InputIndicatorDeps deps;
    deps.environment = [&env] { return env; };
    deps.icons = make_indicator_resource_icon_factory(dll);
    InputIndicatorController controller(deps);
    require(controller.activate(&mgr), "activate for remove-fail test");
    controller.project(input_for(kPinyin));
    ITfSource *held_source = mgr.source_ptr();
    require(held_source != nullptr, "held ITfSource non-null");
    held_source->AddRef(); // test holds raw ref for late unadvise attempt

    controller.deactivate();
    require(sink.refs.load() == 1, "controller broke sink ref even without shell Unadvise");
    require(mgr.refs.load() == 1, "mgr ref released despite RemoveItem failure");
    require(controller.failure_log_count() == 1, "remove failure recorded once");
    // Late shell UnadviseSink on item with stale cookie is harmless.
    const HRESULT uhr = held_source->UnadviseSink(mgr.cookie());
    require(uhr == E_INVALIDARG, "late UnadviseSink returns E_INVALIDARG");
    held_source->Release();
  }

  std::cout << "PASS r76 sink disconnect/readvise and broken RemoveItem cleanup\n";
}

int count_indicator_lines(const std::wstring &log_path) {
  std::ifstream in(log_path.c_str(), std::ios::binary);
  require(in.is_open(), "opt-in diagnostic log file readable");
  int count = 0;
  std::string line;
  while (std::getline(in, line)) {
    if (line.find("INPUT_INDICATOR") != std::string::npos)
      ++count;
  }
  return count;
}

void verify_indicator_log_lines(const std::wstring &log_path, int expected_min) {
  std::ifstream in(log_path.c_str(), std::ios::binary);
  require(in.is_open(), "diagnostic log readable for content audit");
  const char *allowed_reasons[] = {
      "reason=no-langbar-mgr",     "reason=add-item-failed", "reason=icon-load-failed",
      "reason=notify-failed",      "reason=remove-item-failed", "reason=out-of-memory",
      "reason=item-create-failed", "reason=notify-reentry-limit"};
  int found = 0;
  std::string line;
  while (std::getline(in, line)) {
    if (line.find("INPUT_INDICATOR") == std::string::npos)
      continue;
    ++found;
    require(line.find(" INPUT_INDICATOR failed reason=") != std::string::npos,
            "indicator log line uses fixed INPUT_INDICATOR failed reason= format");
    bool known = false;
    for (const char *r : allowed_reasons)
      if (line.find(r) != std::string::npos)
        known = true;
    require(known, "indicator failure reason is a fixed technical literal");
    // Never contain key, candidate, document, conversion or method text.
    for (const char *bad : {"vk=", "text=", "preedit=", "commit=", "candidate=",
                            "symbolic=", "method=", "doc=", "context=", "input_scope="})
      require(line.find(bad) == std::string::npos, std::string("no content field in log: ") + bad);
  }
  require(found == expected_min, "expected exact INPUT_INDICATOR line count");
}

void test_injected_failures_and_diagnostics() {
  HMODULE dll = load_test_dll();
  InputIndicatorDeps real_deps;
  real_deps.icons = make_indicator_resource_icon_factory(dll);

  // Each failed activation lifetime emits at most 1 failure line; the next failed
  // lifetime (after deactivate) emits its own 1 line. Measure deltas in the file.
  // TEMP is redirected to the isolated test profile by the runner; clean tests
  // above all logged 0 failures, so the log file has not been opened yet.
  wchar_t temp_dir[MAX_PATH]{};
  GetTempPathW(MAX_PATH, temp_dir);
  const std::wstring log_path = std::wstring(temp_dir) + L"r76-indicator-diag.log";
  int total_indicator_lines = 0;
  {
    std::ifstream existing(log_path.c_str(), std::ios::binary);
    if (existing.is_open()) {
      std::string line;
      while (std::getline(existing, line))
        if (line.find("INPUT_INDICATOR") != std::string::npos)
          ++total_indicator_lines;
    }
  }

  // 1) activate(nullptr) twice in one failed lifetime -> 1 line.
  {
    InputIndicatorController controller(real_deps);
    require(!controller.activate(nullptr), "activate(nullptr) fails cleanly");
    require(!controller.active() && !controller.item_mounted(), "controller inactive after null mgr");
    require(!controller.activate(nullptr), "retry activate(nullptr) still fails cleanly");
    require(controller.failure_log_count() == 1, "counter: 1 failure per failed lifetime");
    require(count_indicator_lines(log_path) == total_indicator_lines + 1,
            "file: 1 line for first failed lifetime");
    total_indicator_lines = count_indicator_lines(log_path);

    // Deactivate then a fresh failed lifetime with AddItem failure (partial advise
    // before failing) -> +1 line; further failures in that lifetime -> still 1.
    controller.deactivate();
    FakeSink sink;
    FakeLangBarMgr mgr;
    mgr.shell_sink = &sink;
    mgr.add_hr = E_FAIL;
    mgr.partial_on_fail = true;
    require(!controller.activate(&mgr), "partial AddItem failure returns false");
    require(!controller.active() && !controller.item_mounted(), "partial startup cleanly inactive");
    require(!controller.activate(&mgr), "repeated failed startup still fails");
    require(controller.failure_log_count() == 2, "still 1 additional lifetime failure counter");
    require(count_indicator_lines(log_path) == total_indicator_lines + 1,
            "file: +1 line for second failed lifetime");
    require(sink.refs.load() == 1, "partial startup broke sink refs");
    controller.deactivate();
    total_indicator_lines = count_indicator_lines(log_path);
  }

  // 2) Icon factory failure: GetIcon returns E_FAIL/null every time, <=1 diag line,
  //    activation/typing-state projection/deactivation all proceed unblocked.
  {
    FakeSink sink;
    FakeLangBarMgr mgr;
    mgr.shell_sink = &sink;
    InputIndicatorDeps deps = real_deps;
    deps.environment = [] { return IndicatorEnvironment{}; };
    bool allocation_failure = false;
    deps.icons = [&](const IndicatorEnvironment &, IndicatorGlyph) -> HICON {
      if (allocation_failure)
        throw std::bad_alloc();
      return nullptr;
    };
    InputIndicatorController controller(deps);
    // Item itself mounts; icon query failure does not block AddItem.
    require(controller.activate(&mgr), "icon failure never blocks activation");
    require(controller.active() && controller.item_mounted(), "mounted despite icon failure");
    allocation_failure = true;
    ITfLangBarItemButton *item = controller.item_com();
    for (int i = 0; i < 10; ++i) {
      HICON icon = reinterpret_cast<HICON>(1);
      require(FAILED(item->GetIcon(&icon)) && icon == nullptr,
              "icon failure GetIcon returns failed HRESULT and null handle");
    }
    // Accessible text still updates on mode changes and notifies text changes.
    controller.project(input_for(kPinyin));
    require(item_text(*item) == L"Fusion 输入法（拼）", "text updates despite icon failure");
    require(sink.update_calls == 1, "text update still notifies once");
    require(controller.failure_log_count() == 1, "icon failure logs at most 1 line");
    require(count_indicator_lines(log_path) == total_indicator_lines + 1,
            "icon failure file line count delta == 1");
    total_indicator_lines = count_indicator_lines(log_path);
    controller.deactivate();
    require(!controller.active() && sink.refs.load() == 1, "icon-failing item deactivated cleanly");
  }

  // 3) Notify failure (OnUpdate returns E_FAIL): at most 1 diagnostic line per
  //    failed activation lifetime, later state updates still reach sink.
  {
    FakeSink sink;
    FakeLangBarMgr mgr;
    mgr.shell_sink = &sink;
    InputIndicatorDeps deps = real_deps;
    deps.environment = [] { return IndicatorEnvironment{}; };
    InputIndicatorController controller(deps);
    require(controller.activate(&mgr), "activate for notify-fail test");
    sink.next_hr = E_FAIL;
    controller.project(input_for(kPinyin));
    controller.project(input_for(kShuangpin));
    controller.project(input_for(kInactive));
    require(controller.notification_count() == 3, "all 3 notifications attempted");
    require(controller.failure_log_count() == 1, "notify failure logs at most 1 line");
    require(count_indicator_lines(log_path) == total_indicator_lines + 1,
            "notify failure file line count delta == 1");
    total_indicator_lines = count_indicator_lines(log_path);
    sink.next_hr = S_OK;
    controller.project(input_for(kPinyin));
    require(controller.current_glyph() == IndicatorGlyph::Pinyin &&
                sink.flags_log.size() == 4,
            "later updates continue after transient notify failure");
    require(controller.failure_log_count() == 1, "recovery adds no diagnostic");
    controller.deactivate();
    require(sink.refs.load() == 1, "sink released after notify-fail lifecycle");
  }

  verify_indicator_log_lines(log_path, total_indicator_lines);

  FreeLibrary(dll);
  std::cout << "PASS r76 injected failures, fallback non-blocking, <=1 opt-in diag per lifetime\n";
}

void test_reentrant_callbacks() {
  HMODULE dll = load_test_dll();
  const IndicatorIconFactory icons = make_indicator_resource_icon_factory(dll);
  IndicatorEnvironment env;

  // (a) Sink re-entrantly calls GetIcon/GetText inside OnUpdate: no nested OnUpdate.
  {
    FakeSink sink;
    FakeLangBarMgr mgr;
    mgr.shell_sink = &sink;
    InputIndicatorDeps deps;
    deps.environment = [&env] { return env; };
    deps.icons = icons;
    InputIndicatorController controller(deps);
    require(controller.activate(&mgr), "activate reentry-a");
    ITfLangBarItemButton *item = controller.item_com();
    sink.hook = [item](DWORD) {
      HICON h = nullptr;
      if (SUCCEEDED(item->GetIcon(&h)) && h != nullptr)
        DestroyIcon(h);
      BSTR b = nullptr;
      if (SUCCEEDED(item->GetText(&b)) && b != nullptr)
        SysFreeString(b);
    };
    controller.project(input_for(kPinyin));
    require(sink.update_calls == 1 && sink.max_depth == 1,
            "reentrant GetIcon/GetText inside OnUpdate never nests OnUpdate");
    require(controller.failure_log_count() == 0, "reentry-a zero failures");
    controller.deactivate();
    require(sink.refs.load() == 1, "reentry-a sink released");
  }

  // (b) Sink unadvises itself inside OnUpdate: outer flush handles broken sink safely.
  {
    FakeSink sink;
    FakeLangBarMgr mgr;
    mgr.shell_sink = &sink;
    InputIndicatorDeps deps;
    deps.environment = [&env] { return env; };
    deps.icons = icons;
    InputIndicatorController controller(deps);
    require(controller.activate(&mgr), "activate reentry-b");
    const DWORD cookie = mgr.cookie();
    ITfSource *src = mgr.source_ptr();
    src->AddRef();
    sink.hook = [src, cookie](DWORD) { src->UnadviseSink(cookie); };
    controller.project(input_for(kPinyin));
    sink.hook = nullptr;
    require(sink.update_calls == 1, "single OnUpdate before self-unadvise");
    controller.project(input_for(kShuangpin));
    require(sink.update_calls == 1, "no further OnUpdate after self-unadvise");
    require(sink.refs.load() == 1, "sink refs released after self-unadvise");
    src->Release();
    controller.deactivate();
  }

  // (c) Sink calls controller.deactivate() inside OnUpdate: full teardown, sink
  //     reference held across callback prevents UAF, no trailing notifications.
  {
    FakeSink sink;
    FakeLangBarMgr mgr;
    mgr.shell_sink = &sink;
    InputIndicatorDeps deps;
    deps.environment = [&env] { return env; };
    deps.icons = icons;
    InputIndicatorController controller(deps);
    require(controller.activate(&mgr), "activate reentry-c");
    sink.hook = [&controller](DWORD) { controller.deactivate(); };
    controller.project(input_for(kPinyin));
    require(!controller.active() && !controller.item_mounted(), "reentrant deactivate completed");
    require(!mgr.item_added && mgr.remove_calls == mgr.add_calls, "manager item removed symmetrically");
    require(mgr.refs.load() == 1, "mgr COM reference released after reentrant deactivate");
    require(sink.refs.load() == 1, "sink COM reference released after reentrant deactivate");
    controller.project(input_for(kShuangpin));
    require(sink.update_calls == 1, "no notification after reentrant deactivate");
    sink.hook = nullptr;
  }

  // (d) Project a DIFFERENT glyph inside OnUpdate: outer loop converges with exactly
  //     one extra real-change notification and never nests OnUpdate; same-glyph
  //     reentrant project adds zero notifications.
  {
    FakeSink sink;
    FakeLangBarMgr mgr;
    mgr.shell_sink = &sink;
    InputIndicatorDeps deps;
    deps.environment = [&env] { return env; };
    deps.icons = icons;
    InputIndicatorController controller(deps);
    require(controller.activate(&mgr), "activate reentry-d");
    ITfLangBarItemButton *item = controller.item_com();
    int phase = 0;
    sink.hook = [&](DWORD) {
      if (phase == 0) {
        phase = 1;
        controller.project(input_for(kShuangpin)); // re-entrant real change
        controller.project(input_for(kShuangpin)); // duplicate: must add 0 extra
      } else {
        controller.project(input_for(kShuangpin)); // unchanged in later pass
      }
    };
    controller.project(input_for(kPinyin)); // outer Pinyin -> re-entrant Shuangpin
    require(sink.max_depth == 1, "reentrant project never nests OnUpdate");
    require(sink.update_calls == 2, "converged with exactly one extra real-change OnUpdate");
    require(controller.notification_count() == 2, "controller notification counter matches sink");
    require(item_text(*item) == L"Fusion 输入法（双）", "final text converged to re-entrant glyph");
    require(controller.failure_log_count() == 0, "reentry-d zero failures");
    controller.deactivate();
    require(sink.refs.load() == 1, "reentry-d sink released");
  }

  FreeLibrary(dll);
  std::cout << "PASS r76 re-entrant GetIcon/GetText, Unadvise, Deactivate and project\n";
}

void test_repeated_lifetimes_resource_baseline() {
  HMODULE dll = load_test_dll();
  const DWORD user_flag = GR_USEROBJECTS;
  const DWORD gdi_flag = GR_GDIOBJECTS;

  auto run_cycle = [&dll](int index) {
    FakeSink sink;
    FakeLangBarMgr mgr;
    mgr.shell_sink = &sink;
    IndicatorEnvironment env;
    env.high_contrast = (index % 3 == 0); // mix HC dynamic recoloring and default icons
    env.foreground = env.high_contrast ? RGB(255, 255, 255) : RGB(0, 0, 0);
    env.background = env.high_contrast ? RGB(0, 0, 0) : RGB(255, 255, 255);
    env.dpi = (index % 4 == 0) ? 144 : 96;
    InputIndicatorDeps deps;
    deps.environment = [env] { return env; }; // per-cycle immutable value copy
    deps.icons = make_indicator_resource_icon_factory(dll);

    {
      InputIndicatorController controller(deps);
      require(controller.activate(&mgr), "baseline cycle activate");
      controller.project(input_for(kShuangpin));
      controller.project(input_for(kPinyin));
      controller.project(input_for(kInactive));
      ITfLangBarItemButton *item = controller.item_com();
      for (int k = 0; k < 4; ++k) {
        HICON h = nullptr;
        require(SUCCEEDED(item->GetIcon(&h)) && h != nullptr, "cycle GetIcon");
        DestroyIcon(h);
        BSTR t = nullptr, tip = nullptr;
        require(SUCCEEDED(item->GetText(&t)) && SUCCEEDED(item->GetTooltipString(&tip)),
                "cycle GetText/Tooltip");
        SysFreeString(t);
        SysFreeString(tip);
      }
      if (index % 5 == 0) {
        auto in = input_for(kPinyin);
        in.fusion_active = false; // Withdraw -> RemoveItem
        controller.project(in);
        require(!controller.item_mounted(), "baseline cycle withdrawn");
      }
      controller.deactivate();
      require(!controller.active(), "baseline cycle deactivated");
      require(mgr.refs.load() == 1, "baseline cycle mgr refs released");
      require(sink.refs.load() == 1, "baseline cycle sink refs released");
      require(!mgr.item_added && mgr.add_calls == mgr.remove_calls,
              "baseline cycle AddItem/RemoveItem symmetric");
      require(controller.failure_log_count() == 0, "baseline cycle zero failures");
    }
    // Item COM object destroyed after controller and fake refs released.
  };

  for (int w = 0; w < 3; ++w)
    run_cycle(w); // warm up icon/GDI caches before recording baseline

  const DWORD user_base = GetGuiResources(GetCurrentProcess(), user_flag);
  const DWORD gdi_base = GetGuiResources(GetCurrentProcess(), gdi_flag);
  require(user_base > 0, "GetGuiResources USER count readable");

  for (int i = 0; i < 50; ++i)
    run_cycle(i + 3);

  const DWORD user_end = GetGuiResources(GetCurrentProcess(), user_flag);
  const DWORD gdi_end = GetGuiResources(GetCurrentProcess(), gdi_flag);
  require(user_end == user_base,
          "USER objects exact baseline after 50 activate/deactivate cycles (delta=" +
              std::to_string(static_cast<long long>(user_end) - static_cast<long long>(user_base)) + ")");
  require(gdi_end == gdi_base,
          "GDI objects exact baseline after 50 activate/deactivate cycles (delta=" +
              std::to_string(static_cast<long long>(gdi_end) - static_cast<long long>(gdi_base)) + ")");

  FreeLibrary(dll);
  std::cout << "PASS r76 50x repeated activation/deactivation exact COM/USER/GDI baseline\n";
}

} // namespace

int main() {
  try {
    // Set FUSION_TSF_DIAGNOSTICS=1 + FUSION_TSF_LOG before the first diag::enabled()
    // call (which caches process-wide opt-in) and leave it enabled for the run:
    // clean tests assert failure_log_count()==0 and write nothing; only failure
    // tests emit INPUT_INDICATOR lines.
    wchar_t temp_dir[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temp_dir);
    const std::wstring log_path = std::wstring(temp_dir) + L"r76-indicator-diag.log";
    SetEnvironmentVariableW(L"FUSION_TSF_DIAGNOSTICS", L"1");
    SetEnvironmentVariableW(L"FUSION_TSF_LOG", log_path.c_str());
    DeleteFileW(log_path.c_str());

    test_embedded_icons_dpi_and_hc();
    test_item_contract_and_notifications();
    test_sink_disconnect_readvise_and_partial_failures();
    test_reentrant_callbacks();
    test_repeated_lifetimes_resource_baseline();
    test_injected_failures_and_diagnostics();

    SetEnvironmentVariableW(L"FUSION_TSF_LOG", nullptr);
    std::cout << "PASS r76_input_indicator\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << "\n";
    return 1;
  }
}
