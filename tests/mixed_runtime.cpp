// The enhanced Chinese runtime inside the product Host.
//
// Windows now runs the same fcitx5-chinese-addons implementation as the Android build
// (choicky/fcitx5-chinese-addons, pinned in cmake/pins.cmake), so the English
// lexicon and the mixed Chinese/English pipeline are native parts of the engine the Host
// already loads. This check measures that on the real pinned engine and the packed data:
// a Latin word produces an English candidate from the lexicon and commits it, a Chinese
// syllable still produces the Chinese candidate and commits it, the default auxiliary
// filter is still Stroke (MoQi is opt-in through the configuration, unchanged default), and
// a raw string that mixes both produces a candidate carrying both readings which commits as
// the whole mixed text — on Pinyin, on Shuangpin, and on the Ziranma raw the owner reported
// (`woxdmliphone`), whose fused candidate has to be on the first screen and not merely
// somewhere in the list.
//
// Each configuration runs as an isolated process: no TIP is
// registered, no product installation is used and no user configuration is read or
// written (fixtures skip user paths or set a private profile).

#include "fusion/backend.hpp"

#include <crtdbg.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <process.h>
#include <set>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace fusion;

namespace {

void require(bool ok, const char *message) {
  if (!ok)
    throw std::runtime_error(message);
}

struct Driver {
  std::unique_ptr<Backend> backend;
  Binding binding{8101, 1, 1};
  std::uint64_t next = 1;
  CandidatePage page;

  explicit Driver(FcitxBackendOptions options = {})
      : backend(make_fcitx_backend(std::move(options))) {
    if (!backend->healthy() || !backend->bind(binding))
      throw std::runtime_error("the real backend did not bind");
  }

  BackendBatch send(BackendStimulus stimulus) {
    stimulus.binding = binding;
    stimulus.stimulus_id = next++;
    auto batch = backend->send(stimulus);
    for (const auto &operation : batch.operations)
      if (operation.type == BackendOperation::Type::CandidateSnapshot && operation.page)
        page = *operation.page;
    return batch;
  }

  BackendBatch type(const std::string &text) {
    BackendBatch last;
    for (char ch : text) {
      BackendStimulus stimulus{binding, 0, BackendStimulus::Type::Character, ch};
      stimulus.keysym = static_cast<std::uint8_t>(ch);
      last = send(stimulus);
    }
    return last;
  }

  // A key identified by keysym, the way the TSF sends a non-character key.
  BackendBatch keysym(std::uint32_t symbol) {
    BackendStimulus stimulus{binding, 0, BackendStimulus::Type::Character, 0};
    stimulus.keysym = symbol;
    return send(stimulus);
  }

  BackendBatch select(std::int32_t index) {
    BackendStimulus stimulus{binding, 0, BackendStimulus::Type::SelectCandidate};
    stimulus.candidate_index = index;
    return send(stimulus);
  }

  std::string committed(const BackendBatch &batch) const {
    std::string text;
    for (const auto &operation : batch.operations)
      if (operation.type == BackendOperation::Type::CommitText)
        text += operation.text;
    return text;
  }

  std::vector<std::string> texts() const {
    std::vector<std::string> out;
    for (const auto &entry : page.entries)
      out.push_back(entry.text);
    return out;
  }

  std::int32_t index_of(const std::string &text) const {
    for (std::size_t index = 0; index < page.entries.size(); ++index)
      if (page.entries[index].text == text)
        return static_cast<std::int32_t>(index);
    return -1;
  }
};

// Finds `expected` on the candidate screen the engine shows first, and commits it by
// selecting it there. The two Ziranma cases below are members of the bounded insertion class,
// whose whole point is that the fused reading takes the front-row slot behind the Chinese
// head — so "on the first screen" is the promise being checked, not a lucky rank. A candidate
// that needs paging would be a regression, and the paging tests cover paging.
std::string commit_first_screen(Driver &driver, const std::string &expected) {
  const auto index = driver.index_of(expected);
  if (index < 0)
    return std::string();
  return driver.committed(driver.select(index));
}

// 1. A Latin word is an English candidate of the mixed pipeline and commits as itself.
void section_english_candidate() {
  Driver driver;
  // R59: the inventory keeps English that Chinese users mix in; GitHub is curated
  // and in it.
  driver.type("github");
  const auto index = driver.index_of("GitHub");
  require(index >= 0, "the English lexicon did not supply a candidate for \"github\"");
  const auto committed = driver.committed(driver.select(index));
  require(committed == "GitHub", "the English candidate did not commit its own text");
}

// 2. A Chinese syllable is unchanged: the Chinese candidate still comes first and commits.
void section_chinese_candidate() {
  Driver driver;
  driver.type("nihao");
  require(!driver.page.entries.empty(), "the engine produced no candidates for \"nihao\"");
  require(driver.page.entries.front().text == "\u4f60\u597d",
          "the first candidate for \"nihao\" is not the Chinese word");
  const auto committed = driver.committed(driver.select(0));
  require(committed == "\u4f60\u597d", "the Chinese candidate did not commit");
}

// 3. The auxiliary filter still defaults to Stroke: the trigger key enters that band and
//    the engine says so. MoQi is a value of the same option, never the default.
void section_default_auxiliary_filter() {
  Driver driver;
  driver.type("ni");
  require(!driver.page.entries.empty(), "the engine produced no candidates for \"ni\"");
  driver.keysym(0x60); // grave, the default auxiliary-filter trigger
  require(driver.page.aux_up.find("[Stroke Filtering]") != std::string::npos,
          "the default auxiliary filter is not Stroke");
}

// 4-5. The mixed pipeline proper: one raw string that is part Chinese syllables and part
//    English word, one candidate that carries both, and a commit that is that whole mixed
//    string. Sections 1 and 2 above only prove the two halves separately, which a Chinese
//    candidate plus an English candidate in the same list would also satisfy; these read the
//    fused candidate and commit it.
//
//    Both cases are the pinned addon's own, from `test/testmixedengine.cpp` section 2
//    ("woxiangmaiiphone" -> 我想买 iPhone) and `test/testmixedshuangpin.cpp` Part C
//    (Ziranma "woiphone" -> 我 + iPhone), so the expectation is the upstream one and not
//    something written to fit this build. The target is located by its text, on the first
//    screen but not necessarily first: the order inside the screen is the engine's, and a
//    test must not push it around.
void section_mixed_full_pinyin() {
  const std::string expected = "\u6211\u60f3\u4e70iPhone"; // 我想买iPhone
  Driver driver;
  driver.type("woxiangmaiiphone");
  const auto committed = commit_first_screen(driver, expected);
  require(!committed.empty(),
          "no candidate fused the Chinese reading with the English word for "
          "\"woxiangmaiiphone\"");
  require(committed == expected,
          "the fused candidate did not commit the whole mixed text");
}

// 5. The same on the second input method. Ziranma is the engine's default Shuangpin
//    profile, so "wo" is 我 and the rest of the raw is the English word. An even-length
//    English tail is also a run of valid two-letter Ziranma codes, so the classical decoder
//    also has a whole-Han reading of the raw; before the placement fix that sent the fused
//    candidate to page 16, and it now takes the front-row slot behind the Chinese head.
void section_mixed_shuangpin() {
  const std::string expected = "\u6211iPhone"; // 我iPhone
  FcitxBackendOptions options;
  // A user whose group holds Shuangpin: applied in memory through the same normalization
  // the product uses at startup, so nothing is written and the owner's profile is untouched.
  options.fixture_input_methods = {"shuangpin"};
  options.fixture_default_method = "shuangpin";
  Driver driver(std::move(options));
  driver.type("woiphone");
  const auto committed = commit_first_screen(driver, expected);
  require(!committed.empty(),
          "no candidate fused the Ziranma reading with the English word for \"woiphone\"");
  require(committed == expected,
          "the fused Shuangpin candidate did not commit the whole mixed text");
}

// 6. The owner's case (2026-10-23): Ziranma "woxdmliphone" (preedit wo xd ml ip ho ne) must
//    offer 我想买iPhone on the first screen and commit it whole. Not a ranking preference: the
//    candidate was generated all along and landed at index 127, behind the whole classical
//    list, because the bounded insertion class only accepted a canonical English word at the
//    FRONT of the raw ("openaimoxing" -> [OpenAI][模型]). Ziranma produces the trailing shape
//    often — an even-length English tail is also a run of two-letter codes, so "ip ho ne"
//    force-decodes to 蠢货呢 — and the class is position-independent now.
void section_mixed_ziranma_trailing() {
  const std::string expected = "\u6211\u60f3\u4e70iPhone"; // 我想买iPhone
  FcitxBackendOptions options;
  options.fixture_input_methods = {"shuangpin"};
  options.fixture_default_method = "shuangpin";
  Driver driver(std::move(options));
  driver.type("woxdmliphone");
  const auto committed = commit_first_screen(driver, expected);
  require(!committed.empty(),
          "the fused Ziranma reading is not on the first screen for \"woxdmliphone\"");
  require(committed == expected,
          "the fused Ziranma candidate did not commit the whole mixed text");
}

// A separate process per configuration: Fcitx resolves the profile once.
FcitxBackendOptions profile(int size, bool shuangpin, bool symbols, bool moqi) {
  namespace fs = std::filesystem;
  auto user = fs::temp_directory_path() /
              ("fusion-adoption-" + std::to_string(_getpid()) + "-" +
               std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  require(fs::create_directory(user), "isolated profile");
  auto roaming = user / "AppData/Roaming";
  auto local = user / "AppData/Local";
  auto dir = roaming / "Fcitx5/config/fcitx5/conf";
  fs::create_directories(dir);
  fs::create_directories(local);
  std::ofstream conf(dir / "pinyin.conf", std::ios::binary);
  conf << "PageSize=" << size << "\nShuangpinProfile=Ziranma\nLearning=False\nSymbolsEnabled="
       << (symbols ? "True" : "False") << "\nAuxiliaryFilter=" << (moqi ? "MoQi" : "Stroke")
       << "\n";
  if (size == 10) {
    // A short ordinary list with two sources of symbols, entirely in this fixture.
    conf << "ExtBEnabled=False\n";
    fs::create_directories(roaming / "Fcitx5/pinyin");
    std::ofstream phrase(roaming / "Fcitx5/pinyin/customphrase", std::ios::binary);
    phrase << "o,1=猫\n";
    phrase.close();
    require(phrase.good(), "short list fixture");
  }
  conf.close();
  require(conf.good() && !_wputenv_s(L"USERPROFILE", user.c_str()) &&
              !_wputenv_s(L"APPDATA", roaming.c_str()) &&
              !_wputenv_s(L"LOCALAPPDATA", local.c_str()),
          "profile setup");
  FcitxBackendOptions options;
  options.user_path = true;
  options.fixture_candidate_layout = "Horizontal";
  options.fixture_default_method = shuangpin ? "shuangpin" : "pinyin";
  options.fixture_input_methods = {options.fixture_default_method};
  return options;
}

void adoption(int size, const std::string &mode) {
  const bool sp = mode == "shuangpin";
  const bool enabled = mode != "off";
  Driver d(profile(size, sp, enabled, mode == "moqi"));
  const auto start = [&](const std::string &keys) {
    d.backend->reset(d.binding);
    d.page = {};
    d.type(keys);
  };
  if (size == 10) {
    start("o");
    require(!d.page.has_next && d.page.entries.size() == 10 && d.index_of("猫") == 0 &&
                d.index_of("🐈") == 1 && d.index_of("🐱") == 8 && d.index_of("😮") == 9,
            "short list: waiting group must immediately follow ordinary candidates");
    return;
  }
  if (mode == "stroke" || mode == "moqi") {
    start("hao");
    require(d.index_of("👌") >= 0, "unfiltered symbol missing");
    d.keysym(0x60);
    d.type(mode == "stroke" ? "zp" : "nz");
    require(d.page.entries.size() == (mode == "stroke" ? 4u : 1u) && !d.page.has_next &&
                d.index_of("好") == 0 && d.index_of("👌") < 0 && d.committed(d.select(0)) == "好",
            "auxiliary filter selection");
    return;
  }

  // Count matches against the shipped data, independent of the placement policy.
  std::ifstream table("data/fcitx5/pinyin/symbols");
  std::set<std::string> symbols;
  for (std::string word, symbol; table >> word >> symbol;)
    symbols.insert(symbol);
  require(table.eof() && !symbols.empty(), "symbol data");
  const auto page = [&](int count) {
    const auto entries = d.texts();
    require(entries.size() == static_cast<size_t>(size) &&
                std::count_if(entries.begin(), entries.end(),
                              [&](const auto &entry) { return symbols.contains(entry); }) == count,
            "first page symbol count");
  };
  const auto next = [&] {
    require(d.page.has_next, "missing next page");
    d.send({d.binding, 0, BackendStimulus::Type::PageNext});
    require(d.page.has_prev, "page did not advance");
  };
  start(sp ? "dmhw" : "dianhua");
  page(enabled ? 1 : 0);
  require(d.index_of("电话") == 0 && d.index_of("☎") < 0, "telephone pair");
  if (enabled) {
    require(d.index_of("☎️") == 1, "selector spelling");
    const auto shown = d.page.entries[1].text;
    require(d.committed(d.type("2")) == shown, "numbered selection");
  }

  start(sp ? "iijy" : "chijing");
  page(enabled ? 1 : 0);
  if (enabled) {
    require(d.index_of("😦") == d.index_of("吃惊") + 1 && d.index_of("吃惊") >= 0,
            "first symbol placement");
    next();
    require(d.index_of("😧") == 0 && d.index_of("😮") == 1 && d.index_of("😯") == 2 &&
                d.index_of("😲") == 3,
            "waiting group order");
    const auto shown = d.page.entries[2].text;
    require(d.committed(d.type("3")) == shown, "number after paging");
  } else {
    require(d.index_of("赤经") == 1, "ordinary order");
    next();
    page(0);
  }

  start(sp ? "tbxd" : "touxiang");
  page(enabled ? 1 : 0);
  if (enabled) {
    require(d.index_of("🏳") == 1 && d.index_of("头像") >= 0, "multiple source words");
    next();
    require(d.index_of("👤") == 0, "second word symbol");
    const auto shown = d.page.entries.front().text;
    require(d.committed(d.select(0)) == shown, "click after paging");
  } else {
    require(d.index_of("头像") == 1, "ordinary second word");
  }

  for (const auto *word : {"report", "project", "chat"}) {
    start(word);
    require(d.index_of(word) >= 0, "restored English candidate");
  }
  start("ai");
  auto words = d.texts();
  std::erase_if(words, [&](const auto &entry) { return symbols.contains(entry); });
  require(words.size() >= 2 && words[0] == "爱" && words[1] == "AI", "second non-symbol");
}

} // namespace

int main(int argc, char **argv) {
  try {
    // These checks use the untranslated gettext labels. Pin the message locale
    // in this test process before the first Fcitx instance is created.
    require(_putenv_s("LANGUAGE", "") == 0 && _putenv_s("LC_MESSAGES", "") == 0 &&
                _putenv_s("LC_ALL", "C.UTF-8") == 0 && _putenv_s("LANG", "C.UTF-8") == 0,
            "could not set the test message locale");
    _CrtSetDbgFlag(_CRTDBG_ALLOC_MEM_DF | _CRTDBG_LEAK_CHECK_DF);
    if (argc == 3) {
      adoption(std::stoi(argv[1]), argv[2]);
      return 0;
    }
    section_english_candidate();
    section_chinese_candidate();
    section_default_auxiliary_filter();
    section_mixed_full_pinyin();
    section_mixed_shuangpin();
    section_mixed_ziranma_trailing();
    std::printf("PASS the Host runs the enhanced Chinese runtime: English candidates, the "
                "Chinese candidate, the Stroke default, and a mixed Chinese/English "
                "candidate that commits whole on Pinyin and Shuangpin\n");
    return 0;
  } catch (const std::exception &error) {
    std::printf("FAIL %s\n", error.what());
    return 1;
  }
}
