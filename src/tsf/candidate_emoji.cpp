#include "tsf/candidate_emoji.hpp"
#include "tsf/emoji_runs.hpp"
#include <array>
#include <dwrite_2.h>
#include <memory>
#include <string>
#include <wrl/client.h>

namespace fusion::tsf {
using Microsoft::WRL::ComPtr;
namespace {
struct Library {
  HMODULE handle{};
  ~Library() {
    if (handle)
      FreeLibrary(handle);
  }
};
int extent(HDC dc, std::wstring_view s) {
  SIZE size{};
  if (!s.empty())
    GetTextExtentPoint32W(dc, s.data(), static_cast<int>(s.size()), &size);
  return size.cx;
}
TEXTMETRICW metrics(HDC dc) {
  TEXTMETRICW m{};
  GetTextMetricsW(dc, &m);
  return m;
}
bool white_flag(std::wstring_view s) { return s == L"🏳" || s == L"🏳️"; }
void fallback(HDC dc, std::wstring_view s, int x, int top, int n) {
  // On this font the monochrome U+1F3F3 outline itself is hollow. Symbol
  // supplies the flag and pole. Never substitute inside a ZWJ sequence.
  HFONT font = white_flag(s)
                   ? CreateFontW(-MulDiv(n, 3, 4), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0,
                                 0, NONANTIALIASED_QUALITY, 0, L"Segoe UI Symbol")
                   : nullptr;
  HGDIOBJ prev = font ? SelectObject(dc, font) : nullptr;
  RECT box{x, top, x + n, top + n};
  if (font)
    s = s.substr(0, 2);
  DrawTextW(dc, s.data(), static_cast<int>(s.size()), &box,
            DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  if (prev)
    SelectObject(dc, prev);
  if (font)
    DeleteObject(font);
}
} // namespace
// Synchronously borrowed by IDWriteTextLayout::Draw. No retained renderer
// references. Keep the module alive until the last COM interface is released.
struct CandidateEmoji::Renderer final : IDWriteTextRenderer {
  Library lib;
  ComPtr<IDWriteFactory2> w;
  ComPtr<IDWriteTextFormat> fmt;
  int side = 0;
  unsigned next = 0;
  DWORD *out{};
  bool contrast = false, flag = false;
  DWRITE_COLOR_F fg{};
#ifdef FUSION_EMOJI_TEST
  int failure = 0;
  bool block(int stage) const { return stage == failure; }
#else
  bool block(int) const { return false; }
#endif
  STDMETHOD(QueryInterface)(REFIID i, void **p) override {
    *p = nullptr;
    if (i != __uuidof(IUnknown) && i != __uuidof(IDWriteTextRenderer) &&
        i != __uuidof(IDWritePixelSnapping))
      return E_NOINTERFACE;
    *p = this;
    return S_OK;
  }
  STDMETHOD_(ULONG, AddRef)() override { return 2; }
  STDMETHOD_(ULONG, Release)() override { return 1; }
  STDMETHOD(IsPixelSnappingDisabled)(void *, BOOL *b) override {
    *b = TRUE;
    return S_OK;
  }
  STDMETHOD(GetCurrentTransform)(void *, DWRITE_MATRIX *m) override {
    *m = {1, 0, 0, 1, 0, 0};
    return S_OK;
  }
  STDMETHOD(GetPixelsPerDip)(void *, FLOAT *p) override {
    *p = 1;
    return S_OK;
  }
  STDMETHOD(DrawUnderline)(void *, FLOAT, FLOAT, const DWRITE_UNDERLINE *, IUnknown *) override {
    return E_NOTIMPL;
  }
  STDMETHOD(DrawStrikethrough)(void *, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH *,
                               IUnknown *) override {
    return E_NOTIMPL;
  }
  STDMETHOD(DrawInlineObject)(void *, FLOAT, FLOAT, IDWriteInlineObject *, BOOL, BOOL,
                              IUnknown *) override {
    return E_NOTIMPL;
  }
  HRESULT raster(float x, float y, DWRITE_MEASURING_MODE mode, const DWRITE_GLYPH_RUN *run,
                 DWRITE_COLOR_F c) {
    ComPtr<IDWriteGlyphRunAnalysis> a;
    if (block(6))
      return E_FAIL;
    HRESULT hr = w->CreateGlyphRunAnalysis(run, nullptr, DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC,
                                           mode, DWRITE_GRID_FIT_MODE_DISABLED,
                                           DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE, x, y, &a);
    if (FAILED(hr))
      return hr;
    RECT rc{};
    hr = a->GetAlphaTextureBounds(DWRITE_TEXTURE_ALIASED_1x1, &rc);
    if (FAILED(hr))
      return hr;
    int width = rc.right - rc.left, height = rc.bottom - rc.top;
    if (!width || !height)
      return S_OK;
    if (rc.left < 0 || rc.top < 0 || rc.right > side || rc.bottom > side)
      return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    if (block(7))
      return E_FAIL;
    // Never let an allocation exception escape a COM callback.
    std::unique_ptr<BYTE[]> buf(new (std::nothrow) BYTE[width * height]);
    if (!buf)
      return E_OUTOFMEMORY;
    hr = a->CreateAlphaTexture(DWRITE_TEXTURE_ALIASED_1x1, &rc, buf.get(), UINT32(width * height));
    if (FAILED(hr))
      return hr;
    for (int j = 0; j < height; j++)
      for (int i = 0; i < width; i++) {
        int u = rc.left + i, v = rc.top + j;
        int alpha = int(buf[j * width + i] * c.a + .5f);
        auto &p = out[v * side + u];
        auto mix = [&](int k, float value) {
          return DWORD(value * alpha + ((p >> k) & 255) * (255 - alpha) / 255.f + .5f) << k;
        };
        p = mix(24, 1) | mix(16, c.r) | mix(8, c.g) | mix(0, c.b);
      }
    return S_OK;
  }
  HRESULT callback_status = S_OK;
  STDMETHOD(DrawGlyphRun)(void *, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE m,
                          const DWRITE_GLYPH_RUN *run, const DWRITE_GLYPH_RUN_DESCRIPTION *desc,
                          IUnknown *) override {
    // A layout can finish with S_OK even after the callback failed. Preserve
    // the first failed layer, including a request to fit a smaller glyph.
    if (callback_status == S_OK)
      callback_status = draw_run(x, y, m, run, desc);
    return callback_status;
  }
  HRESULT draw_run(float x, float y, DWRITE_MEASURING_MODE m, const DWRITE_GLYPH_RUN *run,
                   const DWRITE_GLYPH_RUN_DESCRIPTION *desc) {
    // Preserve interior strokes: recolouring every COLR layer erases them.
    if (contrast)
      return raster(x, y, m, run, fg);
    if (block(5))
      return E_FAIL;
    ComPtr<IDWriteColorGlyphRunEnumerator> e;
    HRESULT hr = w->TranslateColorGlyphRun(x, y, run, desc, m, nullptr, 0, &e);
    if (hr == DWRITE_E_NOCOLOR) {
      if (flag)
        return S_FALSE; // This font has only the hollow outline for this cluster.
      return raster(x, y, m, run, fg);
    }
    if (FAILED(hr))
      return hr;
    for (;;) {
      BOOL more = FALSE;
      hr = e->MoveNext(&more);
      if (FAILED(hr) || !more)
        return hr;
      const DWRITE_COLOR_GLYPH_RUN *r{};
      hr = e->GetCurrentRun(&r);
      if (FAILED(hr))
        return hr;
      hr = raster(r->baselineOriginX, r->baselineOriginY, m, &r->glyphRun,
                  r->paletteIndex == 0xffff ? fg : r->runColor);
      if (FAILED(hr))
        return hr;
    }
  }
  // At most 32 x 256² x 4 = 8 MiB, plus at most 128 UTF-16 units per key.
  struct Item {
    std::wstring key;
    COLORREF colour{};
    HBITMAP bmp{};
    ~Item() { DeleteObject(bmp); }
  };
  std::array<Item, 32> cache{};
  HDC mem{};
  ~Renderer() {
#ifdef FUSION_EMOJI_TEST
    if (fmt)
      --CandidateEmoji::live_interfaces;
    if (w)
      --CandidateEmoji::live_interfaces;
#endif
    if (mem)
      DeleteDC(mem);
  }
  bool init() {
    if (block(1))
      return false;
    lib.handle = LoadLibraryExW(L"dwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!lib.handle)
      return false;
    auto address = GetProcAddress(lib.handle, "DWriteCreateFactory");
    if (!address || block(2))
      return false;
    decltype(&DWriteCreateFactory) create{};
    static_assert(sizeof create == sizeof address);
    memcpy(&create, &address, sizeof create);
    if (FAILED(create(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory2),
                      reinterpret_cast<IUnknown **>(w.GetAddressOf()))))
      return false;
#ifdef FUSION_EMOJI_TEST
    ++CandidateEmoji::live_interfaces;
#endif
    ComPtr<IDWriteFontCollection> fonts;
    UINT32 index = 0;
    BOOL exists = FALSE;
    if (block(3) || FAILED(w->GetSystemFontCollection(&fonts)) ||
        FAILED(fonts->FindFamilyName(L"Segoe UI Emoji", &index, &exists)) || !exists)
      return false;
    mem = CreateCompatibleDC(nullptr);
    return !!mem;
  }
  // S_FALSE is local to a cluster. Failed HRESULTs disable this renderer.
  HRESULT render(const std::wstring &key, int ascent) {
    // Use the GDI baseline. Scale the whole layout about its centre if the
    // actual ink (including fallback glyphs) would cross any side of the cell.
    float n = float(side);
    for (float scale : {.76f, .65f, .5f, .375f, .25f}) {
      ComPtr<IDWriteTextLayout> layout;
      if (block(4) ||
          FAILED(w->CreateTextLayout(key.data(), UINT32(key.size()), fmt.Get(), n, n, &layout)))
        return E_FAIL;
      if (FAILED(layout->SetFontSize(n * scale, {0, UINT32(key.size())})))
        return E_FAIL;
      DWRITE_LINE_METRICS line{};
      UINT32 count{};
      if (FAILED(layout->GetLineMetrics(&line, 1, &count)))
        return E_FAIL;
      if (count != 1)
        return S_FALSE;
      memset(out, 0, side * side * sizeof(DWORD));
      float y = scale == .76f ? float(ascent) - line.baseline : (n - line.height) * .5f;
      callback_status = S_OK;
      HRESULT hr = layout->Draw(nullptr, this, 0, y);
      if (callback_status == S_FALSE)
        return S_FALSE;
      if (FAILED(callback_status))
        hr = callback_status;
      if (block(10) || hr == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER))
        continue;
      if (FAILED(hr))
        return hr;
      return !block(9) && std::any_of(out, out + side * side, [](DWORD v) { return v != 0; })
                 ? S_OK
                 : S_FALSE;
    }
    return S_FALSE;
  }
  HRESULT draw(HDC dst, int x, int y, int n, int ascent, std::wstring key, COLORREF colour,
               bool hc) {
    if (!mem && !init())
      return E_FAIL;
    if (n != side || hc != contrast || ascent != cached_ascent) {
#ifdef FUSION_EMOJI_TEST
      if (fmt)
        --CandidateEmoji::live_interfaces;
#endif
      if (FAILED(w->CreateTextFormat(L"Segoe UI Emoji", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                     DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, float(n),
                                     L"en-US", fmt.ReleaseAndGetAddressOf())))
        return E_FAIL;
#ifdef FUSION_EMOJI_TEST
      ++CandidateEmoji::live_interfaces;
#endif
      if (FAILED(fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER)) ||
          FAILED(fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP)))
        return E_FAIL;
      for (auto &c : cache)
        c.key.clear();
      side = n;
      contrast = hc;
      cached_ascent = ascent;
    }
    Item *item = nullptr;
    for (auto &c : cache)
      if (c.key == key && c.colour == colour) {
        item = &c;
        break;
      }
    if (!item) {
      item = &cache[next++ % cache.size()];
      item->key.clear();
      DeleteObject(item->bmp);
      BITMAPINFO bi{};
      bi.bmiHeader = {sizeof(BITMAPINFOHEADER), n, -n, 1, 32};
      void *bits = nullptr;
      item->bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
      if (!item->bmp)
        return E_FAIL;
      out = static_cast<DWORD *>(bits);
      fg = {GetRValue(colour) / 255.f, GetGValue(colour) / 255.f, GetBValue(colour) / 255.f, 1};
      flag = white_flag(key);
#ifdef FUSION_EMOJI_TEST
      ++rasterizations;
#endif
      HRESULT hr = render(key, ascent);
      if (FAILED(hr))
        return hr;
      // A matching key and null bitmap cache a no-ink or no-fit result.
      if (hr == S_FALSE) {
        DeleteObject(item->bmp);
        item->bmp = nullptr;
      }
      item->key = std::move(key);
      item->colour = colour;
    }
    if (!item->bmp)
      return S_FALSE;
    auto prev = SelectObject(mem, item->bmp);
    if (!prev)
      return E_FAIL;
    BOOL ok = !block(8) &&
              GdiAlphaBlend(dst, x, y, n, n, mem, 0, 0, n, n, {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
    SelectObject(mem, prev);
    return ok ? S_OK : E_FAIL;
  }
  int cached_ascent = 0;
};
CandidateEmoji::~CandidateEmoji() { reset(); }
void CandidateEmoji::reset() {
  delete renderer_;
  renderer_ = nullptr;
}
int CandidateEmoji::width(HDC dc, std::wstring_view s) {
  int total = 0;
  while (!s.empty()) {
    auto r = emoji::run(s);
    total += r.colour ? metrics(dc).tmHeight : extent(dc, s.substr(0, r.length));
    s.remove_prefix(r.length);
  }
  return total;
}
bool CandidateEmoji::paint(HDC dc, std::wstring_view s, int x, int top, int right, COLORREF colour,
                           bool hc, bool detail) {
  if (s.empty())
    return false;
  auto first = emoji::run(s);
  if (!first.colour && first.length == s.size())
    return false;
  SetTextColor(dc, colour);
  auto m = metrics(dc);
  int n = m.tmHeight;
  bool shorten = !detail && width(dc, s) > right - x;
  int end = shorten ? right - extent(dc, L"…") : right;
  while (!s.empty()) {
    auto r = emoji::run(s);
    auto part = s.substr(0, r.length);
    int advance = r.colour ? n : extent(dc, part);
    if (!detail && advance > end - x) {
      if (!r.colour) {
        size_t fit = 0;
        while (fit < part.size()) {
          auto len = emoji::next(part.substr(fit)).length;
          if (extent(dc, part.substr(0, fit + len)) > end - x)
            break;
          fit += len;
        }
        if (fit)
          TextOutW(dc, x, top, part.data(), int(fit));
        x += extent(dc, part.substr(0, fit));
      }
      break;
    }
    if (!r.colour)
      TextOutW(dc, x, top, part.data(), int(part.size()));
    else {
      // A detail popup can be placed in a band narrower than a whole line.
      const int side = detail ? (std::min)(n, (std::max)(1, right - x)) : n;
      const int y = top + (n - side) / 2;
      bool drawn = false;
      // A fixed size rejection is cheaper than copying an unbounded key to cache it.
      if (!failed_ && !(hc && white_flag(part)) && side > 0 && side <= 256 &&
          part.size() + size_t(r.request) <= 128) {
        HRESULT result = E_FAIL;
        try {
          if (!renderer_)
            renderer_ = new Renderer;
#ifdef FUSION_EMOJI_TEST
          ++attempts;
          renderer_->failure = fail_stage;
#endif
          std::wstring key(part);
          if (r.request)
            key += L'\ufe0f';
          result = renderer_->draw(dc, x, y, side, MulDiv(m.tmAscent, side, n), std::move(key),
                                   colour, hc);
        } catch (...) {
          result = E_FAIL;
        }
        drawn = result == S_OK;
        if (FAILED(result)) {
          failed_ = true;
          reset();
        }
      }
      if (!drawn)
        fallback(dc, part, x, y, side);
    }
    x += advance;
    s.remove_prefix(r.length);
  }
  if (shorten && x < right) {
    RECT box{x, top, right, top + n};
    DrawTextW(dc, L"…", 1, &box, DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
  }
  return true;
}
} // namespace fusion::tsf
