// R77: isolated CandidateView surfaces. Optional dump mode also builds against
// the unmodified baseline. No tray lookup, real input or system setting change.
#include "tsf/candidate_view.hpp"
#include "tsf/service.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#ifdef FUSION_SYMBOL_PLACEMENT_TEST
#include "symbolplacement.h"
#include <dwrite.h>
#include <map>
#include <wrl/client.h>
#endif
#include <psapi.h>
#include <string>
#include <vector>
namespace fusion::tsf {
void TextService::on_candidate_hit(void *, std::uint64_t, CandidateAction, std::int32_t) {}
void TextService::note_layout_change(void *, std::uint64_t) {}
void TextService::place_candidate_from_anchor(void *, std::uint64_t) {}
void TextService::note_candidate_capacity(void *, std::uint64_t, int) {}
void TextService::on_candidate_settings_request(void *, std::uint64_t) {}
} // namespace fusion::tsf
namespace {
using namespace fusion;
using namespace fusion::tsf;
int dpi = 96, layout = 0, pt = 11, theme = 0, sample = 0, selected = 0;
void check(bool ok, int line) {
  if (!ok) {
    printf("FAIL line %d dpi %d layout %d pt %d theme %d sample %d selection %d\n", line, dpi,
           layout, pt, theme, sample, selected);
    exit(1);
  }
}
#define REQUIRE(x) check(!!(x), __LINE__)
bool narrow = false;
bool display(POINT, HWND, RECT &work, int &scale) {
  work = {0, 0, narrow ? 680 : 3200, 2200};
  scale = dpi;
  return true;
}
struct Canvas {
  HDC dc = CreateCompatibleDC(nullptr);
  int w, h;
  DWORD *pixels{};
  HBITMAP bmp;
  HGDIOBJ old;
  Canvas(int width, int height) : w(width), h(height) {
    BITMAPINFO bi{};
    bi.bmiHeader = {40, w, -h, 1, 32};
    bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, reinterpret_cast<void **>(&pixels), nullptr, 0);
    REQUIRE(bmp);
    old = SelectObject(dc, bmp);
    memset(pixels, 0, w * h * 4);
  }
  ~Canvas() {
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
  }
  void save(FILE *file) {
    GdiFlush();
    fwrite(&w, 4, 1, file);
    fwrite(&h, 4, 1, file);
    fwrite(pixels, 4, w * h, file);
  }
};
CandidatePage page_for(const std::string &text) {
  CandidatePage p;
  p.font.size_pt = pt;
  p.page_size = 5;
  p.total_pages = 1;
  p.layout = layout == 1 ? CandidateLayout::Vertical : CandidateLayout::Horizontal;
  p.arrangement = layout == 2 ? CandidateArrangement::Scroll : CandidateArrangement::Page;
  p.cursor_index = selected ? 0 : -1;
  CandidateEntry e;
  e.text = text;
  p.entries.push_back(e);
  return p;
}
void appearance(CandidateView &view) {
  SystemAppearance a{};
  a.theme_known = true;
  a.light_theme = theme == 0;
  a.high_contrast = theme == 2;
  if (a.high_contrast) {
    a.window = RGB(0, 0, 0);
    a.window_text = RGB(255, 255, 255);
    a.highlight = RGB(255, 255, 255);
    a.highlight_text = 0;
  }
  view.set_appearance_override(a);
}
void show(CandidateView &v, const CandidatePage &p) {
  appearance(v);
  v.show(p, {130, 100});
  REQUIRE(v.dpi() == dpi);
}
void dump(CandidateView &v, const char *filename, bool plain) {
  FILE *f = nullptr;
  fopen_s(&f, filename, "wb");
  REQUIRE(f);
  for (int scale : {96, 144})
    for (theme = 0; theme < (plain ? 2 : 3); theme++)
      for (layout = 0; layout < 4; layout++)
        for (selected = 0; selected < 2; selected++) {
          dpi = scale;
          auto p = page_for(plain ? "候选ABC" : "投降 🏳");
          if (layout == 3) {
            p.entries[0].text = plain ? "候选文字 ABC 123 候选文字 ABC 123"
                                      : "投降 🏳　头像 👤　耳朵 "
                                        "👂　🇺🇸　👨‍👩‍👧‍👦　☀　© "
                                        "↕ "
                                        "♂";
          } else
            for (auto s : {"头像 👤", "耳朵 👂", "🇺🇸", "👨‍👩‍👧‍👦", "☀", "© ↕ ♂"}) {
              CandidateEntry e;
              e.text = plain ? "汉字 abc" : s;
              p.entries.push_back(e);
            }
          if (theme == 2) {
            if (layout == 3)
              p.entries[0].text = "😀 😡 1️⃣ 2️⃣　" + p.entries[0].text;
            else {
              p.entries[1].text = "😀 😡";
              p.entries[2].text = "1️⃣ 2️⃣";
            }
          }
          p.page_size = 7;
          for (size_t j = 0; j < p.entries.size(); j++)
            p.entries[j].label = std::to_string(j + 1) + ". ";
          show(v, p);
          if (layout == 3) {
            auto slot = v.layout().slots[0];
            SendMessageW(v.window(), WM_MOUSEMOVE, 0,
                         MAKELPARAM((slot.left + slot.right) / 2, (slot.top + slot.bottom) / 2));
          }
          bool tip = layout == 3;
          HWND hwnd = tip ? v.tip_window() : v.window();
          RECT rc{};
          REQUIRE(hwnd && IsWindowVisible(hwnd) && GetClientRect(hwnd, &rc));
          Canvas c(rc.right, rc.bottom);
          if (tip)
            v.paint_tip_surface(c.dc, c.w, c.h);
          else
            v.paint_panel_surface(c.dc);
          c.save(f);
          if (plain)
            for (const auto &rect : v.layout().slots)
              fwrite(&rect, sizeof rect, 1, f);
          v.hide();
        }
  fclose(f);
}
#ifdef FUSION_EMOJI_TEST
void splitter() {
  for (std::wstring_view s : {L"🏳", L"👤", L"👂", L"👨‍👩‍👧‍👦", L"👍🏽", L"🇺🇸",
                              L"1️⃣", L"#⃣", L"☀️", L"🏴\U000e0067\U000e0062\U000e007f"}) {
    auto c = emoji::next(s);
    REQUIRE(c.colour && c.length == s.size());
  }
  REQUIRE(!emoji::next(L"☀︎").colour);
  REQUIRE(emoji::next(L"☀").request);
  std::wstring mixed = L"中文👂abc";
  REQUIRE(emoji::run(mixed).length == 2 && emoji::run(mixed.substr(2)).length == 2 &&
          emoji::run(mixed.substr(4)).length == 3);
  for (const std::string &s :
       std::vector<std::string>{"👨‍👩‍👧‍👦", "🇺🇸", "1️⃣", "👍🏽", "☀︎"}) {
    auto lines =
        wrap_detail_runs({{s + s, TextRole::Body, 0}}, 1,
                         [](const std::string &part, TextRole) { return int(part.size()); });
    REQUIRE(lines.size() == 2 && lines.front().front().text == s && lines.back().front().text == s);
  }
  REQUIRE(!emoji::next(L"A\ufe0f").colour && !emoji::next(L"汉\ufe0f").colour);
  std::wstring malformed = {0xdc00, 0xd800, L'x'};
  REQUIRE(emoji::run(malformed).length == 3);
  std::wstring excluded = L"0123456789#*©®™ℹ‼⁉Ⓜ〰〽㊗㊙▪▫▶◀◻◼◽◾☑✔✖♀♂⚧";
  for (wchar_t ch = 0x2190; ch <= 0x21ff; ch++)
    excluded += ch;
  for (auto c : excluded) {
    REQUIRE(!emoji::next(std::wstring(1, c)).colour);
    const bool known =
        c < 0x2190 || c > 0x21ff || (c >= 0x2194 && c <= 0x2199) || c == 0x21a9 || c == 0x21aa;
    REQUIRE(emoji::next(std::wstring(1, c) + L"️").colour == known);
  }
}
void symbols(const char *file) {
  std::ifstream in(file);
  std::string line;
  int count = 0;
  while (std::getline(in, line)) {
    auto s = line.substr(line.find(' ') + 1);
    if (s.empty())
      continue;
    std::wstring w(s.size(), 0);
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), w.data(),
                                int(w.size()));
    REQUIRE(n > 0);
    w.resize(n);
    REQUIRE(emoji::run(w).length == w.size());
    std::string back(s.size(), 0);
    REQUIRE(WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), n, back.data(),
                                int(back.size()), nullptr, nullptr) == int(s.size()));
    REQUIRE(s == back);
    count++;
  }
  printf("symbols %d\n", count);
  REQUIRE(count > 6200);
}
#ifdef FUSION_SYMBOL_PLACEMENT_TEST
// Compare the body alone. The candidate number, selection and neighbouring slots
// must not distinguish two otherwise identical offers.
std::vector<DWORD> picture(CandidateView &view, const std::string &symbol) {
  show(view, page_for(symbol));
  RECT panel{};
  REQUIRE(GetClientRect(view.window(), &panel));
  Canvas c(panel.right, panel.bottom);
  view.paint_panel_surface(c.dc);
  GdiFlush();
  const auto cell = view.layout().text_rect(0);
  std::vector<DWORD> pixels;
  for (int y = cell.top; y < cell.bottom; ++y)
    for (int x = cell.left; x < cell.right; ++x)
      pixels.push_back(c.pixels[y * c.w + x] & 0xffffff);
  view.hide();
  REQUIRE(!pixels.empty());
  return pixels;
}

// Segoe UI Emoji 1.70 contains both U+1F431 and U+1F63A (glyphs 1138 and
// 2378). All their colour layers have identical outlines. Neither is missing.
bool known_cat_face_font() {
  using Microsoft::WRL::ComPtr;
  ComPtr<IDWriteFactory> factory;
  REQUIRE(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                        reinterpret_cast<IUnknown **>(factory.GetAddressOf()))));
  ComPtr<IDWriteFontCollection> fonts;
  ComPtr<IDWriteFontFamily> family;
  ComPtr<IDWriteFont> font;
  ComPtr<IDWriteFontFace> face;
  ComPtr<IDWriteLocalizedStrings> versions;
  UINT32 index = 0;
  BOOL found = FALSE;
  REQUIRE(SUCCEEDED(factory->GetSystemFontCollection(&fonts)));
  REQUIRE(SUCCEEDED(fonts->FindFamilyName(L"Segoe UI Emoji", &index, &found)) && found);
  REQUIRE(SUCCEEDED(fonts->GetFontFamily(index, &family)));
  REQUIRE(SUCCEEDED(family->GetFirstMatchingFont(
      DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &font)));
  REQUIRE(SUCCEEDED(font->GetInformationalStrings(DWRITE_INFORMATIONAL_STRING_VERSION_STRINGS,
                                                  &versions, &found)) &&
          found);
  wchar_t version[128]{};
  REQUIRE(SUCCEEDED(versions->GetString(0, version, 128)));
  REQUIRE(SUCCEEDED(font->CreateFontFace(&face)));
  const UINT32 points[]{0x1f431, 0x1f63a};
  UINT16 ids[2]{};
  REQUIRE(SUCCEEDED(face->GetGlyphIndices(points, 2, ids)));
  return std::wstring_view(version) == L"Version 1.70" && ids[0] == 1138 && ids[1] == 2378;
}

void distinct_offers(CandidateView &view, const char *file) {
  std::ifstream in(file);
  std::map<std::string, std::vector<std::string>> words;
  for (std::string word, symbol; in >> word >> symbol;)
    words[word].push_back(symbol);
  REQUIRE(words.size() == 5354);
  dpi = 144;
  int collisions = 0;
  for (theme = 0; theme < 2; ++theme) {
    std::map<std::string, std::vector<DWORD>> cache;
    bool checked_cat = false;
    size_t total = 0;
    sample = 0;
    for (const auto &[word, symbols] : words) {
      ++sample;
      const auto offered = pinyin::displaySymbols(symbols);
      if (word == "上下")
        REQUIRE(offered == std::vector<std::string>({"↕", "↕️"}));
      total += offered.size();
      for (size_t i = 0; i < offered.size(); ++i) {
        if (offered.size() == 1)
          continue;
        auto &pixels = cache[offered[i]];
        if (pixels.empty())
          pixels = picture(view, offered[i]);
        for (size_t j = 0; j < i; ++j) {
          const bool same = pixels == cache.at(offered[j]);
          if (word == "猫脸" && offered[j] == "\U0001F431" && offered[i] == "\U0001F63A") {
            checked_cat = true;
            if (!same)
              printf("U+1F431/U+1F63A exception no longer needed (theme %d)\n", theme);
            else if (known_cat_face_font()) {
              printf("Segoe UI Emoji 1.70 U+1F431/U+1F63A exception (theme %d)\n", theme);
              continue;
            }
          }
          if (same) {
            printf("duplicate picture: theme %d group %d slots %zu %zu\n", theme, sample, j, i);
            ++collisions;
          }
        }
      }
    }
    printf("theme %d groups %zu offers %zu\n", theme, words.size(), total);
    REQUIRE(checked_cat);
    REQUIRE(total == 6264);
  }
  REQUIRE(collisions == 0);
  // Windows builds without cloud input. Exercise the pinned boundary functions
  // with a pending slot, then remove it and check the first page stays full.
  REQUIRE(pinyin::deferSymbol(3, 3, true));
  REQUIRE(pinyin::waitingPosition(5, 3, true) - 1 == 3);
  REQUIRE(pinyin::waitingPosition(3, 7, false) == 3);
}
#endif
void failures() {
  for (int stage = 1; stage <= 8; stage++) {
    Canvas c(100, 100);
    CandidateEmoji e;
    e.fail_stage = stage;
    for (int i = 0; i < 3; i++) {
      PatBlt(c.dc, 0, 0, 100, 100, WHITENESS);
      REQUIRE(e.paint(c.dc, L"🏳", 0, 0, 100, 0, false));
      GdiFlush();
      REQUIRE(std::any_of(c.pixels, c.pixels + 10000,
                          [](DWORD p) { return (p & 0xffffff) != 0xffffff; }));
    }
    if (e.attempts != 1)
      printf("failure stage %d attempts %d\n", stage, e.attempts);
    REQUIRE(e.attempts == 1);
  }
}
void local_failures() {
  for (int fault : {9, 10, 0}) {
    CandidateEmoji e;
    Canvas c(100, 100);
    e.fail_stage = fault;
    std::wstring odd = L"☀";
    if (!fault)
      odd.append(129, L'\ufe0f');
    auto before = CandidateEmoji::rasterizations;
    for (int i = 0; i < 3; i++)
      REQUIRE(e.paint(c.dc, odd, 0, 0, 100, 0, false));
    REQUIRE(CandidateEmoji::rasterizations - before == (fault ? 1u : 0u));
    e.fail_stage = 0;
    PatBlt(c.dc, 0, 0, 100, 100, WHITENESS);
    REQUIRE(e.paint(c.dc, L"👂", 0, 0, 100, 0, false));
    GdiFlush();
    REQUIRE(std::any_of(c.pixels, c.pixels + 10000,
                        [](DWORD p) { return GetBValue(p) > 180 && GetRValue(p) < 80; }));
  }
}
void lifetime(HWND owner) {
  auto cycle = [&]() {
    CandidateView v;
    v.set_tray_bridge(CandidateView::no_tray_bridge());
    v.set_display_reader(display);
    REQUIRE(v.ensure_created(nullptr, nullptr, 0, owner, true));
    for (int pass = 0; pass < 4; pass++) {
      dpi = pass % 2 ? 144 : 96;
      pt = 11;
      layout = 0;
      theme = pass % 3;
      selected = 1;
      show(v, page_for("👤☀👂👨‍👩‍👧‍👦🏳🇺🇸1️⃣"));
      Canvas c(600, 120);
      v.paint_panel_surface(c.dc);
      v.hide();
    }
    v.destroy();
    GdiFlush();
  };
  auto resources = []() {
    PROCESS_MEMORY_COUNTERS_EX pc{};
    HANDLE process = GetCurrentProcess();
    REQUIRE(
        GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&pc), sizeof pc));
    return std::array<size_t, 4>{GetGuiResources(process, GR_GDIOBJECTS),
                                 GetGuiResources(process, GR_USEROBJECTS),
                                 CandidateEmoji::live_interfaces, pc.PrivateUsage};
  };
  for (int i = 0; i < 12; i++)
    cycle();
  auto start = resources();
  for (int i = 0; i < 40; i++)
    cycle();
  auto finish = resources();
  printf("GDI USER retained-COM private %zu %zu %zu %zu -> %zu %zu %zu %zu\n", start[0], start[1],
         start[2], start[3], finish[0], finish[1], finish[2], finish[3]);
  REQUIRE(start[0] == finish[0] && start[1] == finish[1] && !start[2] && !finish[2]);
  // Windows heaps retain committed pages. Bound drift separately from handle equality.
  REQUIRE(finish[3] <= start[3] + 1024 * 1024);
}
void high_contrast(CandidateView &v) {
  dpi = 144;
  pt = 24;
  theme = 2;
  layout = 0;
  auto capture = [&](const std::string &s, bool tip) {
    auto p = page_for(s);
    if (tip)
      p.entries[0].text += "  候选内容候选内容候选内容候选内容";
    show(v, p);
    auto slot = v.layout().slots[0];
    if (tip)
      SendMessageW(v.window(), WM_MOUSEMOVE, 0,
                   MAKELPARAM((slot.left + slot.right) / 2, (slot.top + slot.bottom) / 2));
    RECT rc{};
    auto handle = tip ? v.tip_window() : v.window();
    REQUIRE(handle && IsWindowVisible(handle) && GetClientRect(handle, &rc));
    Canvas c(rc.right, rc.bottom);
    if (tip)
      v.paint_tip_surface(c.dc, c.w, c.h);
    else
      v.paint_panel_surface(c.dc);
    GdiFlush();
    auto r = v.layout().text_rect(0);
    const int size = v.line_height();
    int x = tip ? 9 : r.left, y = tip ? 9 : r.top + (r.bottom - r.top - size) / 2;
    std::vector<DWORD> pixels;
    for (int j = 0; j < size; j++)
      for (int i = 0; i < size; i++)
        pixels.push_back(c.pixels[(j + y) * c.w + x + i] & 0xffffff);
    v.hide();
    return pixels;
  };
  int differences = 0;
  for (selected = 0; selected < 2; selected++)
    for (bool tip : {false, true}) {
      bool faces = capture("😀", tip) != capture("😡", tip);
      bool digits = capture("1️⃣", tip) != capture("2️⃣", tip);
      printf("HC selected=%d detail=%d distinct faces=%d digits=%d\n", selected, tip, faces,
             digits);
      differences += int(faces) + int(digits);
    }
  REQUIRE(differences == 8);
}
void matrix(CandidateView &v) {
  narrow = true;
  int cases = 0;
  for (int scale : {96, 120, 144, 192})
    for (int points : {6, 11, 48})
      for (layout = 0; layout < 3; layout++)
        for (theme = 0; theme < 3; theme++)
          for (selected = 0; selected < 2; selected++) {
            dpi = scale;
            pt = points;
            sample = 0;
            for (std::string symbol :
                 {"🏳", "👤", "👂", "👨‍👩‍👧‍👦", "🇺🇸", "1️⃣", "👍🏽"}) {
              auto p = page_for(symbol);
              show(v, p);
              REQUIRE(p.entries.front().text == symbol);
              auto rect = v.layout().text_rect(0);
              int h = v.line_height();
              RECT rc{};
              REQUIRE(GetClientRect(v.window(), &rc));
              Canvas c(rc.right, rc.bottom);
              v.paint_panel_surface(c.dc);
              auto inspect = [&](Canvas &surface, int x, int y, COLORREF background) {
                GdiFlush();
                int ink = 0, chroma = 0;
                for (int j = y; j < y + h; j++)
                  for (int i = x; i < x + h; i++) {
                    REQUIRE(i >= 0 && j >= 0 && i < surface.w && j < surface.h);
                    DWORD pixel = surface.pixels[j * surface.w + i];
                    int r = GetBValue(pixel), g = GetGValue(pixel), b = GetRValue(pixel);
                    if (RGB(r, g, b) == background)
                      continue;
                    ink++;
                    if (std::abs(r - g) > 10 || std::abs(g - b) > 10)
                      chroma++;
                  }
                REQUIRE(ink > 1);
                if (theme == 2)
                  REQUIRE(chroma == 0);
                else if (sample != 0 && sample != 4)
                  REQUIRE(chroma > 0);
              };
              inspect(c, rect.left, rect.top + (rect.bottom - rect.top - h) / 2,
                      selected ? v.palette().selection : v.palette().background);
              p.entries[0].text += "  " + std::string(1200 / pt, 'W');
              show(v, p);
              auto slot = v.layout().slots[0];
              SendMessageW(v.window(), WM_MOUSEMOVE, 0,
                           MAKELPARAM((slot.left + slot.right) / 2, (slot.top + slot.bottom) / 2));
              REQUIRE(v.tip_window() && IsWindowVisible(v.tip_window()) &&
                      GetClientRect(v.tip_window(), &rc));
              Canvas t(rc.right, rc.bottom);
              v.paint_tip_surface(t.dc, t.w, t.h);
              int pad = MulDiv(6, dpi, 96);
              inspect(t, pad, pad, v.palette().background);
              v.hide();
              sample++;
              cases++;
            }
          }
  printf("surface pairs %d\n", cases);
}
#endif
} // namespace
int main(int argc, char **argv) {
  HWND owner = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, nullptr,
                               nullptr);
  REQUIRE(owner);
  CandidateView view;
  view.set_tray_bridge(CandidateView::no_tray_bridge());
  view.set_display_reader(display);
  REQUIRE(view.ensure_created(nullptr, nullptr, 0, owner, true));
  if (argc == 3)
    dump(view, argv[1], std::string(argv[2]) == "plain");
#ifdef FUSION_EMOJI_TEST
  else if (argc == 2) {
    symbols(argv[1]);
#ifdef FUSION_SYMBOL_PLACEMENT_TEST
    distinct_offers(view, argv[1]);
#endif
  } else {
    splitter();
    failures();
    local_failures();
    lifetime(owner);
    high_contrast(view);
    matrix(view);
  }
#endif
  view.destroy();
  DestroyWindow(owner);
  REQUIRE(CandidateView::production_tray_lookup_count() == 0);
  return 0;
}
