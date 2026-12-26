#include "tsf/input_indicator.hpp"

#include "tsf/diag.hpp"
#include "tsf/guids.hpp"
#include "tsf/icon_resources.hpp"

#include <ctffunc.h>
#include <oleauto.h>
#include <strsafe.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <new>
#include <utility>
#include <array>

namespace fusion::tsf {

struct InputIndicatorSharedState {
  // Shared between the controller and the COM item via shared_ptr so a late shell
  // callback after teardown can never touch a freed controller. The item never
  // calls back into the controller after `alive` becomes false (callbacks cleared).
  bool alive = true;
  IndicatorGlyph glyph = IndicatorGlyph::BrandOnly;
  IndicatorEnvironment env{};
  IndicatorIconFactory icon_factory;
  std::function<void()> on_icon_request;

  ComRef<ITfLangBarItemSink> sink;
  DWORD sink_cookie = 0;
  DWORD next_cookie = 1;
  std::uint64_t sink_generation = 1;
  bool sink_advised_dirty = false;
};

namespace {

HMODULE self_module() noexcept {
  HMODULE module = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                         GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     reinterpret_cast<LPCWSTR>(&read_indicator_environment), &module);
  return module;
}

bool high_contrast_now() noexcept {
  using GetHighContrastStateFn = BOOL(WINAPI *)(UINT *);
  static const auto get_state = [] {
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    return user32 != nullptr
               ? reinterpret_cast<GetHighContrastStateFn>(
                     GetProcAddress(user32, "GetHighContrastState"))
               : nullptr;
  }();
  if (get_state != nullptr) {
    UINT state = 0;
    if (get_state(&state))
      return state != 0;
  }
  HIGHCONTRASTW info{};
  info.cbSize = sizeof(info);
  return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(info), &info, 0) != 0 &&
         (info.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

int system_dpi_now() noexcept {
  using GetDpiForSystemFn = UINT(WINAPI *)();
  static const auto get_dpi = [] {
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    return user32 != nullptr
               ? reinterpret_cast<GetDpiForSystemFn>(GetProcAddress(user32, "GetDpiForSystem"))
               : nullptr;
  }();
  if (get_dpi != nullptr) {
    const UINT dpi = get_dpi();
    if (dpi >= 48 && dpi <= 960)
      return static_cast<int>(dpi);
  }
  if (HDC screen = GetDC(nullptr)) {
    const int dpi = GetDeviceCaps(screen, LOGPIXELSY);
    ReleaseDC(nullptr, screen);
    if (dpi >= 48 && dpi <= 960)
      return dpi;
  }
  return 96;
}

HRESULT make_text_bstr(IndicatorGlyph glyph, BSTR *out) noexcept {
  if (out == nullptr)
    return E_POINTER;
  *out = nullptr;
  BSTR value = SysAllocString(indicator_accessible_text(glyph));
  if (value == nullptr)
    return E_OUTOFMEMORY;
  *out = value;
  return S_OK;
}

HRESULT remove_item(ITfLangBarItemMgr *manager, ITfLangBarItem *item) noexcept {
  try {
    return manager->RemoveItem(item);
  } catch (...) {
    return E_FAIL;
  }
}

int resource_id_for(IndicatorGlyph glyph, bool dark) noexcept {
  switch (glyph) {
  case IndicatorGlyph::Shuangpin:
    return dark ? IDI_FUSION_DARK_SHUANGPIN : IDI_FUSION_SHUANGPIN;
  case IndicatorGlyph::Pinyin:
    return dark ? IDI_FUSION_DARK_PINYIN : IDI_FUSION_PINYIN;
  case IndicatorGlyph::English:
    return dark ? IDI_FUSION_DARK_ENGLISH : IDI_FUSION_ENGLISH;
  case IndicatorGlyph::BrandOnly:
  case IndicatorGlyph::Withdraw:
    return IDI_FUSION_BRAND; // static monochrome brand F
  }
  return IDI_FUSION_BRAND;
}

// Recolors the white glyph family to exact system HC foreground
// on a system background field, preserving every embedded pixel and alpha shape
// without loading any font or changing process state. Returns caller-owned HICON.
HICON make_hc_glyph_icon(HMODULE module, int res_id, int pixels, COLORREF fg,
                         COLORREF bg) noexcept {
  HICON source = static_cast<HICON>(
      LoadImageW(module, MAKEINTRESOURCEW(res_id), IMAGE_ICON, pixels, pixels, 0));
  if (source == nullptr)
    return nullptr;

  HBITMAP src_color = nullptr;
  HBITMAP src_mask = nullptr;
  HDC hdc = nullptr;
  HBITMAP dst_color = nullptr;
  HBITMAP dst_mask = nullptr;
  HICON result = nullptr;
  void *dst_bits = nullptr;
  BITMAPINFO bmi{};
  std::array<unsigned char, 48 * 48 * 4> src_buf{};
  ICONINFO info{};

  if (!GetIconInfo(source, &info))
    goto cleanup;
  src_color = info.hbmColor;
  src_mask = info.hbmMask;

  hdc = CreateCompatibleDC(nullptr);
  if (hdc == nullptr)
    goto cleanup;

  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = pixels;
  bmi.bmiHeader.biHeight = -pixels; // top-down BGRA
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;

  if (GetDIBits(hdc, src_color, 0, static_cast<UINT>(pixels), src_buf.data(), &bmi,
                DIB_RGB_COLORS) != pixels)
    goto cleanup;

  dst_color = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &dst_bits, nullptr, 0);
  dst_mask = CreateBitmap(pixels, pixels, 1, 1, nullptr); // all-zero mask: opaque color DIB
  if (dst_color == nullptr || dst_mask == nullptr || dst_bits == nullptr)
    goto cleanup;

  {
    const int fg_r = GetRValue(fg), fg_g = GetGValue(fg), fg_b = GetBValue(fg);
    const int bg_r = GetRValue(bg), bg_g = GetGValue(bg), bg_b = GetBValue(bg);
    auto *dst = static_cast<unsigned int *>(dst_bits);
    const std::size_t count = static_cast<std::size_t>(pixels) * pixels;
    for (std::size_t i = 0; i < count; ++i) {
      const unsigned char *p = &src_buf[i * 4]; // B, G, R, A in memory
      // The white glyph alpha is the coverage mask.
      const int coverage = p[3];
      const int r = (bg_r * (255 - coverage) + fg_r * coverage + 127) / 255;
      const int g = (bg_g * (255 - coverage) + fg_g * coverage + 127) / 255;
      const int b = (bg_b * (255 - coverage) + fg_b * coverage + 127) / 255;
      dst[i] = 0xff000000u | (static_cast<unsigned int>(r) << 16) |
               (static_cast<unsigned int>(g) << 8) | static_cast<unsigned int>(b);
    }

    ICONINFO out_info{};
    out_info.fIcon = TRUE;
    out_info.hbmMask = dst_mask;
    out_info.hbmColor = dst_color;
    result = CreateIconIndirect(&out_info);
  }

cleanup:
  if (dst_mask != nullptr)
    DeleteObject(dst_mask);
  if (dst_color != nullptr)
    DeleteObject(dst_color);
  if (src_color != nullptr)
    DeleteObject(src_color);
  if (src_mask != nullptr)
    DeleteObject(src_mask);
  if (hdc != nullptr)
    DeleteDC(hdc);
  DestroyIcon(source);
  return result;
}

// The COM language-bar button itself. Implements ITfLangBarItemButton (accessible
// text, icon, inert clicks/menus) and ITfSource (the shell advises its
// ITfLangBarItemSink through this when AddItem runs). Holds only shared_ptr to the
// shared state block, never a raw controller pointer.
class InputModeLangBarItem final : public ITfLangBarItemButton, public ITfSource {
public:
  explicit InputModeLangBarItem(std::shared_ptr<InputIndicatorSharedState> state)
      : state_(std::move(state)) {}

  STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
    if (ppv == nullptr)
      return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfLangBarItem) ||
        IsEqualIID(riid, IID_ITfLangBarItemButton)) {
      *ppv = static_cast<ITfLangBarItemButton *>(this);
      AddRef();
      return S_OK;
    }
    if (IsEqualIID(riid, IID_ITfSource)) {
      *ppv = static_cast<ITfSource *>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }

  STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }

  STDMETHODIMP_(ULONG) Release() override {
    const ULONG count = --refs_;
    if (count == 0)
      delete this;
    return count;
  }

  // ITfLangBarItem
  STDMETHODIMP GetInfo(TF_LANGBARITEMINFO *pInfo) override {
    if (pInfo == nullptr)
      return E_POINTER;
    *pInfo = TF_LANGBARITEMINFO{};
    pInfo->clsidService = CLSID_FusionTsfTextService;
    pInfo->guidItem = GUID_LBI_INPUTMODE;
    pInfo->dwStyle = TF_LBI_STYLE_BTN_BUTTON | TF_LBI_STYLE_SHOWNINTRAY;
    pInfo->ulSort = 0;
    (void)StringCchCopyW(pInfo->szDescription, ARRAYSIZE(pInfo->szDescription), L"Fusion 输入法");
    return S_OK;
  }

  STDMETHODIMP GetStatus(DWORD *pdwStatus) override {
    if (pdwStatus == nullptr)
      return E_POINTER;
    *pdwStatus = 0;
    return S_OK;
  }

  STDMETHODIMP Show(BOOL fShow) override {
    (void)fShow; // Windows owns layout visibility; no-op.
    return S_OK;
  }

  STDMETHODIMP GetTooltipString(BSTR *pbstrToolTip) override {
    return make_text_bstr(state_->glyph, pbstrToolTip);
  }

  // ITfLangBarItemButton
  STDMETHODIMP OnClick(TfLBIClick click, POINT pt, const RECT *prcArea) override {
    // Inert: Windows retains its own switcher; Fusion has no click action in R76.
    (void)click;
    (void)pt;
    (void)prcArea;
    return S_OK;
  }

  STDMETHODIMP InitMenu(ITfMenu *pMenu) override {
    (void)pMenu; // Inert: contributes no menu items.
    return S_OK;
  }

  STDMETHODIMP OnMenuSelect(UINT wID) override {
    (void)wID; // Inert.
    return S_OK;
  }

  STDMETHODIMP GetIcon(HICON *phIcon) override try {
    if (phIcon == nullptr)
      return E_POINTER;
    *phIcon = nullptr;
    if (!state_->alive)
      return E_FAIL; // system fallback stays available; nothing blocks.
    if (state_->on_icon_request)
      state_->on_icon_request();
    // Re-check after potential shell callback re-entry (incl. teardown).
    if (!state_->alive || !state_->icon_factory)
      return E_FAIL;
    HICON icon = state_->icon_factory(state_->env, state_->glyph);
    if (icon == nullptr)
      return E_FAIL; // caller gets null and Windows draws its system fallback
    *phIcon = icon;
    return S_OK;
  } catch (...) {
    return E_FAIL;
  }

  STDMETHODIMP GetText(BSTR *pbstrText) override {
    return make_text_bstr(state_->glyph, pbstrText);
  }

  // ITfSource
  STDMETHODIMP AdviseSink(REFIID riid, IUnknown *punk, DWORD *pdwCookie) override try {
    if (pdwCookie == nullptr)
      return E_POINTER;
    *pdwCookie = 0;
    if (punk == nullptr)
      return E_INVALIDARG;
    if (!IsEqualIID(riid, IID_ITfLangBarItemSink))
      return E_INVALIDARG;
    if (!state_->alive)
      return E_FAIL;
    ITfLangBarItemSink *sink_ptr = nullptr;
    const HRESULT hr = punk->QueryInterface(IID_ITfLangBarItemSink,
                                            reinterpret_cast<void **>(&sink_ptr));
    if (FAILED(hr) || sink_ptr == nullptr)
      return FAILED(hr) ? hr : E_NOINTERFACE;
    if (!state_->alive) {
      sink_ptr->Release();
      return E_FAIL;
    }
    // Replaces any previous sink reference cleanly.
    state_->sink = ComRef<ITfLangBarItemSink>(sink_ptr);
    DWORD cookie = state_->next_cookie++;
    if (cookie == 0) {
      cookie = state_->next_cookie++;
      if (cookie == 0)
        cookie = 1;
    }
    state_->sink_cookie = cookie;
    *pdwCookie = cookie;
    ++state_->sink_generation;
    state_->sink_advised_dirty = true;
    return S_OK;
  } catch (...) {
    return E_FAIL;
  }

  STDMETHODIMP UnadviseSink(DWORD dwCookie) override {
    if (!state_->sink || dwCookie != state_->sink_cookie)
      return E_INVALIDARG;
    state_->sink.reset();
    state_->sink_cookie = 0;
    ++state_->sink_generation;
    state_->sink_advised_dirty = false;
    return S_OK;
  }

private:
  ~InputModeLangBarItem() {
    state_->sink.reset();
    state_->sink_cookie = 0;
  }

  std::shared_ptr<InputIndicatorSharedState> state_;
  std::atomic<ULONG> refs_{1};
};

} // namespace

IndicatorEnvironment read_indicator_environment() noexcept {
  IndicatorEnvironment env;
  DWORD value = 0, size = sizeof(value), type = 0;
  const auto result = RegGetValueW(
      HKEY_CURRENT_USER, LR"(Software\Microsoft\Windows\CurrentVersion\Themes\Personalize)",
      L"SystemUsesLightTheme", RRF_RT_REG_DWORD, &type, &value, &size);
  env.light_taskbar = light_taskbar_value(result, type, size, value);
  env.high_contrast = high_contrast_now();
  env.foreground = GetSysColor(COLOR_WINDOWTEXT);
  env.background = GetSysColor(COLOR_WINDOW);
  env.dpi = system_dpi_now();
  return env;
}

int indicator_small_icon_pixels(int dpi) noexcept {
  if (dpi <= 0)
    dpi = 96;
  int pixels = MulDiv(16, dpi, 96);
  if (pixels < 16)
    pixels = 16;
  if (pixels > 48)
    pixels = 48;
  return pixels;
}

const wchar_t *indicator_accessible_text(IndicatorGlyph glyph) noexcept {
  switch (glyph) {
  case IndicatorGlyph::Shuangpin:
    return L"Fusion 输入法（双）";
  case IndicatorGlyph::Pinyin:
    return L"Fusion 输入法（拼）";
  case IndicatorGlyph::English:
    return L"Fusion 输入法（英）";
  case IndicatorGlyph::BrandOnly:
  case IndicatorGlyph::Withdraw:
    return L"Fusion 输入法"; // neutral brand text when no mode glyph is claimed
  }
  return L"Fusion 输入法";
}

double indicator_contrast_ratio(COLORREF a, COLORREF b) noexcept {
  auto linear = [](int channel) {
    const double c = static_cast<double>(channel) / 255.0;
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
  };
  const double la = 0.2126 * linear(GetRValue(a)) + 0.7152 * linear(GetGValue(a)) +
                    0.0722 * linear(GetBValue(a));
  const double lb = 0.2126 * linear(GetRValue(b)) + 0.7152 * linear(GetGValue(b)) +
                    0.0722 * linear(GetBValue(b));
  const double hi = la >= lb ? la : lb;
  const double lo = la >= lb ? lb : la;
  return (hi + 0.05) / (lo + 0.05);
}

IndicatorIconFactory make_indicator_resource_icon_factory(HMODULE module) {
  HMODULE bound_module = module != nullptr ? module : self_module();
  return [bound_module](const IndicatorEnvironment &env, IndicatorGlyph glyph) -> HICON {
    if (bound_module == nullptr)
      return nullptr;
    const int px = indicator_small_icon_pixels(env.dpi);
    const int res_id = resource_id_for(glyph, !env.high_contrast && env.light_taskbar);
    if (env.high_contrast && glyph != IndicatorGlyph::BrandOnly &&
        glyph != IndicatorGlyph::Withdraw)
      return make_hc_glyph_icon(bound_module, res_id, px, env.foreground, env.background);
    // Fresh non-shared icon on every call: caller owns and DestroyIcons it.
    return static_cast<HICON>(
        LoadImageW(bound_module, MAKEINTRESOURCEW(res_id), IMAGE_ICON, px, px, 0));
  };
}

InputIndicatorController::InputIndicatorController(InputIndicatorDeps deps)
    : deps_(std::move(deps)) {}

InputIndicatorController::~InputIndicatorController() { deactivate(); }

bool InputIndicatorController::activate(ITfLangBarItemMgr *mgr) noexcept try {
  if (!active_ && changing_mount_)
    return false;
  if (active_)
    return true; // repeated activation on one lifetime is idempotent
  if (item_ || mgr_)
    teardown_item(); // clear any partial leftovers from a previous attempt

  if (!lifetime_open_) {
    lifetime_open_ = true;
    failure_logged_ = false;
  }
  if (mgr == nullptr) {
    record_failure("no-langbar-mgr");
    return false;
  }

  if (!deps_.environment)
    deps_.environment = read_indicator_environment;
  if (!deps_.icons)
    deps_.icons = make_indicator_resource_icon_factory(deps_.icon_module);
  state_ = std::make_shared<InputIndicatorSharedState>();
  state_->glyph = current_glyph_;
  const IndicatorIconFactory icon_source = deps_.icons;
  state_->icon_factory = [this, icon_source](const IndicatorEnvironment &env,
                                            IndicatorGlyph glyph) -> HICON {
    HICON icon = nullptr;
    try {
      icon = icon_source(env, glyph);
    } catch (...) {
      // Same fallback as a missing resource.
    }
    if (icon == nullptr)
      record_failure("icon-load-failed");
    return icon;
  };
  state_->on_icon_request = [this] {
    try {
      on_item_icon_request();
    } catch (...) {
      record_failure("icon-load-failed");
      throw;
    }
  };

  auto *raw = new (std::nothrow) InputModeLangBarItem(state_);
  if (raw == nullptr) {
    record_failure("out-of-memory");
    state_->alive = false;
    state_.reset();
    return false;
  }
  ITfLangBarItemButton *button = nullptr;
  const HRESULT qi_hr =
      raw->QueryInterface(IID_ITfLangBarItemButton, reinterpret_cast<void **>(&button));
  raw->Release(); // item_ owns the QI reference
  if (FAILED(qi_hr) || button == nullptr) {
    record_failure("item-create-failed");
    state_->alive = false;
    state_.reset();
    return false;
  }
  item_ = ComRef<ITfLangBarItemButton>(button);
  mgr_ = ComRef<ITfLangBarItemMgr>(mgr);
  mgr_->AddRef();

  active_ = true;
  // Add the item at activation; the shell reads initial icon/text during AddItem.
  apply_presentation();
  if (!item_added_) {
    // Failed startup leaves the controller cleanly inactive (Windows fallback
    // remains); lifetime_open_ stays true so repeated startup attempts within
    // one failed activation lifetime still emit at most one diagnostic.
    teardown_item();
    return false;
  }
  return true;
} catch (...) {
  record_failure("activation-failed");
  teardown_item();
  return false;
}

void InputIndicatorController::deactivate() noexcept {
  teardown_item();
  state_.reset();
  lifetime_open_ = false;
  failure_logged_ = false;
  current_glyph_ = IndicatorGlyph::BrandOnly;
}

void InputIndicatorController::project(const IndicatorDisplayInput &input) noexcept try {
  current_glyph_ = decide_indicator_glyph(input);
  if (!active_)
    return;
  apply_presentation();
} catch (...) {
  projection_failed();
}

void InputIndicatorController::projection_failed() noexcept {
  record_failure("projection-failed");
  teardown_item();
}

void InputIndicatorController::apply_presentation() {
  if (!active_ || !state_ || !state_->alive || !mgr_)
    return;
  if (changing_mount_)
    return; // re-entrant call during AddItem/RemoveItem; outer loop re-checks state

  changing_mount_ = true;
  for (int pass = 0; pass < 4; ++pass) {
    if (!active_ || !state_ || !state_->alive)
      break;
    const IndicatorGlyph glyph = current_glyph_;
    state_->glyph = glyph;
    state_->env = deps_.environment();

    if (glyph == IndicatorGlyph::Withdraw) {
      // Row 1: Withdraw removes Fusion's item and never covers another IME.
      unmount_item();
      if (current_glyph_ == glyph)
        break; // unmounted (or already unmounted); nothing to notify
      continue; // re-check latest current_glyph_ after RemoveItem re-entry
    }

    if (!item_added_) {
      mgr_->AddRef();
      ComRef<ITfLangBarItemMgr> manager(mgr_.get());
      item_->AddRef();
      ComRef<ITfLangBarItemButton> button(item_.get());
      HRESULT hr = E_FAIL;
      try {
        hr = manager->AddItem(button.get());
      } catch (...) {
        // Roll back a partially advised item below.
      }
      if (!active_ || item_.get() != button.get()) {
        remove_item(manager.get(), button.get());
        return;
      }
      if (FAILED(hr)) {
        record_failure("add-item-failed");
        // Partial startup rollback: ensure not left half-added and break sink refs.
        remove_item(mgr_.get(), item_.get());
        if (state_) {
          state_->sink.reset();
          state_->sink_cookie = 0;
          ++state_->sink_generation;
          state_->sink_advised_dirty = false;
        }
        item_added_ = false;
        last_notified_valid_ = false;
        break; // inactive mount; failure cannot block activation/input/close
      }
      item_added_ = true;
      // Shell queried initial icon/text inside AddItem: no redundant OnUpdate.
      last_notified_sig_ = compute_signature();
      last_notified_valid_ = state_->sink.get() != nullptr;
      last_sink_generation_ = state_->sink_generation;
      state_->sink_advised_dirty = false;
      continue; // re-check whether AddItem re-entry changed current_glyph_
    }
    break;
  }
  changing_mount_ = false;

  if (!active_ || !item_added_ || !state_ || !state_->alive)
    return;
  if (!state_->sink) {
    last_notified_valid_ = false;
    return;
  }
  const RenderedSignature target = compute_signature();
  if (state_->sink_advised_dirty || state_->sink_generation != last_sink_generation_ ||
      !last_notified_valid_ || target != last_notified_sig_)
    flush_update();
}

void InputIndicatorController::unmount_item() {
  if (!item_added_ || !state_ || !mgr_)
    return;
  auto state = state_;
  mgr_->AddRef();
  ComRef<ITfLangBarItemMgr> manager(mgr_.get());
  item_->AddRef();
  ComRef<ITfLangBarItemButton> button(item_.get());
  item_added_ = false; // set before RemoveItem so re-entrant flush never notifies
  const HRESULT hr = remove_item(manager.get(), button.get());
  if (FAILED(hr))
    record_failure("remove-item-failed");
  // Break any sink reference the shell did not unadvise itself.
  if (state_ != state)
    return;
  state_->sink.reset();
  state_->sink_cookie = 0;
  ++state_->sink_generation;
  state_->sink_advised_dirty = false;
  last_notified_valid_ = false;
}

void InputIndicatorController::teardown_item() {
  active_ = false; // re-entrant callbacks from here see inactive controller
  changing_mount_ = true;
  if (state_ && item_added_ && mgr_ && item_) {
    mgr_->AddRef();
    ComRef<ITfLangBarItemMgr> manager(mgr_.get());
    item_->AddRef();
    ComRef<ITfLangBarItemButton> button(item_.get());
    item_added_ = false;
    const HRESULT hr = remove_item(manager.get(), button.get());
    if (FAILED(hr))
      record_failure("remove-item-failed");
  }
  item_added_ = false;
  changing_mount_ = false;
  if (state_) {
    // Break sink references, drop callbacks and discard pending notifications.
    state_->alive = false;
    state_->on_icon_request = nullptr;
    state_->icon_factory = nullptr;
    state_->sink.reset();
    state_->sink_cookie = 0;
    ++state_->sink_generation;
    state_->sink_advised_dirty = false;
  }
  item_.reset();
  mgr_.reset();
  last_notified_valid_ = false;
  last_notified_sig_ = RenderedSignature{};
  in_update_ = false;
}

void InputIndicatorController::flush_update() {
  if (in_update_)
    return; // already notifying; outer loop re-reads effective state
  int guard = 0;
  while (active_ && item_added_ && state_ && state_->alive) {
    if (!state_->sink)
      return;
    const RenderedSignature target = compute_signature();
    const bool sink_dirty =
        state_->sink_advised_dirty || state_->sink_generation != last_sink_generation_;
    if (!sink_dirty && last_notified_valid_ && target == last_notified_sig_)
      return; // unchanged effective rendering: zero notification

    DWORD flags = TF_LBI_ICON | TF_LBI_TEXT | TF_LBI_TOOLTIP;
    if (!sink_dirty && last_notified_valid_ && target.glyph == last_notified_sig_.glyph)
      flags = TF_LBI_ICON; // icon/visual resources changed; text and tooltip did not

    last_notified_sig_ = target;
    last_notified_valid_ = true;
    last_sink_generation_ = state_->sink_generation;
    state_->sink_advised_dirty = false;

    ITfLangBarItemSink *sink_raw = state_->sink.get();
    sink_raw->AddRef(); // hold across re-entrant UnadviseSink inside OnUpdate
    ComRef<ITfLangBarItemSink> hold(sink_raw);
    in_update_ = true;
    ++notification_count_;
    const HRESULT hr = hold->OnUpdate(flags);
    in_update_ = false;

    if (FAILED(hr))
      record_failure("notify-failed");
    // Recheck after re-entry: teardown/Withdraw broke sink or item lifetime.
    if (!active_ || !item_added_ || !state_->alive)
      return; // pending notifications discarded by teardown
    if (++guard >= 8) {
      record_failure("notify-reentry-limit");
      return;
    }
  }
}

void InputIndicatorController::on_item_icon_request() {
  ++icon_request_count_;
  if (!active_ || !state_ || !state_->alive)
    return;
  // Next icon request re-evaluates HC/system colors/DPI resources.
  state_->env = deps_.environment();
  if (in_update_ || changing_mount_)
    return; // shell already inside OnUpdate callback: return fresh icon directly
  if (!item_added_)
    return;
  if (compute_signature() != last_notified_sig_ || state_->sink_advised_dirty)
    flush_update();
}

InputIndicatorController::RenderedSignature
InputIndicatorController::compute_signature() const noexcept {
  RenderedSignature sig;
  sig.glyph = state_ ? state_->glyph : current_glyph_;
  if (state_) {
    const bool dynamic = sig.glyph != IndicatorGlyph::BrandOnly;
    sig.high_contrast = dynamic && state_->env.high_contrast;
    sig.light_taskbar = dynamic && !sig.high_contrast && state_->env.light_taskbar;
    sig.pixels = indicator_small_icon_pixels(state_->env.dpi);
    if (sig.high_contrast) {
      sig.fg = state_->env.foreground;
      sig.bg = state_->env.background;
    }
  }
  return sig;
}

void InputIndicatorController::record_failure(const char *fixed_reason) noexcept {
  if (!lifetime_open_ || failure_logged_)
    return; // at most one failure diagnostic per failed activation lifetime
  failure_logged_ = true;
  ++failure_log_count_;
  // Fixed literal technical reason only: no key, candidate, document, method or HRESULT text.
  try {
    diag::diagf("INPUT_INDICATOR", "failed reason=%s", fixed_reason);
  } catch (...) {
    // Best-effort only, including under memory pressure.
  }
}

} // namespace fusion::tsf
