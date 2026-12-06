// Real-engine checks for the R67 QuickPhrase editor. It needs a writable throwaway
// profile (FUSION_TEST_QUICKPHRASE_PROFILE must contain the directories StandardPaths
// resolves Fcitx's per-user configuration and data to); otherwise it prints SKIP, naming
// them, and touches nothing.
//
// The hard requirement this file exists for: the bytes of one fixture must be decoded the
// same way by the Host's reader (parse_set at src/fcitx/quickphrase_settings.cpp) and by
// the running pinned quickphrase addon, and the addon must offer and commit exactly what
// the reader holds. The addon is observed through the product path only: the engine's own
// pinyin v-mode calls IQuickPhrase::trigger and IQuickPhrase::setBuffer, and the candidates
// that reach the panel are the ones this test compares. The reader and the addon share the
// same bytes, the same PkgData roots and the same running instance, so a decoding
// difference cannot hide behind two processes.
//
// Everything else in here is the same rule applied to the rest of the feature: the writer
// round-trips its own output through both paths, a disabled set's phrases disappear from
// the engine, and files are only ever written where the product writes them (the isolated
// profile). The packaged sets are measured, not modified: their SHA-256 is recorded before
// the first write and required unchanged at the end.

#include "fusion/backend.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <fcitx-utils/standardpaths.h>

using namespace fusion;
namespace fs = std::filesystem;

namespace {

int failures = 0;

void require(bool value, const std::string &message) {
  if (!value) {
    throw std::runtime_error(message);
  }
}

void check(bool value, const std::string &message) {
  if (!value) {
    std::cerr << "FAIL " << message << '\n';
    ++failures;
  }
}

bool inside(const fs::path &root, const fs::path &candidate) {
  auto candidatePart = candidate.begin();
  for (auto rootPart = root.begin(); rootPart != root.end(); ++rootPart, ++candidatePart) {
    if (rootPart->empty() && rootPart == root.begin()) {
      continue;
    }
    if (candidatePart == candidate.end() || *candidatePart != *rootPart) {
      return false;
    }
  }
  return true;
}

fs::path user_data_root() {
  return fcitx::StandardPaths::global().userDirectory(fcitx::StandardPathsType::PkgData);
}

fs::path user_config_root() {
  return fcitx::StandardPaths::global().userDirectory(fcitx::StandardPathsType::Config);
}

fs::path main_file() { return user_data_root() / "data" / "QuickPhrase.mb"; }

fs::path sets_directory() { return user_data_root() / "data" / "quickphrase.d"; }

std::string read_text(const fs::path &path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return {};
  }
  return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

void write_text(const fs::path &path, const std::string &bytes) {
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  output.close();
  if (!output) {
    throw std::runtime_error("could not write " + path.string());
  }
}

std::string sha256(const fs::path &path) {
  const auto bytes = read_text(path);
  BCRYPT_ALG_HANDLE algorithm = nullptr;
  require(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0,
          "the SHA-256 provider is available");
  std::array<UCHAR, 32> digest{};
  const auto status = BCryptHash(algorithm, nullptr, 0,
                                 reinterpret_cast<PUCHAR>(const_cast<char *>(bytes.data())),
                                 static_cast<ULONG>(bytes.size()), digest.data(),
                                 static_cast<ULONG>(digest.size()));
  BCryptCloseAlgorithmProvider(algorithm, 0);
  require(status >= 0, "the SHA-256 digest is computed");
  constexpr char hex[] = "0123456789abcdef";
  std::string text;
  for (const auto byte : digest) {
    text.push_back(hex[byte >> 4]);
    text.push_back(hex[byte & 0xf]);
  }
  return text;
}

std::size_t backup_count(const fs::path &directory, const std::string &set_name) {
  std::size_t count = 0;
  std::error_code ec;
  for (fs::directory_iterator iterator(directory, ec), end; !ec && iterator != end;
       iterator.increment(ec)) {
    const auto name = iterator->path().filename().string();
    if (name.starts_with(set_name + ".") && name.ends_with(".bak")) {
      ++count;
    }
  }
  return count;
}

fs::path backup_directory() {
  const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
  require(size != 0, "LOCALAPPDATA is part of the isolated profile");
  std::wstring value(static_cast<std::size_t>(size), L'\0');
  const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", value.data(), size);
  require(length != 0 && length < size, "LOCALAPPDATA can be read");
  value.resize(length);
  return fs::path(value) / L"fusion-settings" / L"backups" / L"quickphrase";
}

const QuickPhraseSet *find_set(const QuickPhraseSetList &list, const std::string &name) {
  for (const auto &set : list.sets) {
    if (set.name == name) {
      return &set;
    }
  }
  return nullptr;
}

// The fixture. Every line below is one of the loader's rules; the reader and the addon
// must agree line by line. The keyword prefix "zz" keeps it away from the shipped sets.
constexpr char fixture[] =
    "zzhi\thello\n"                         // plain record
    "zzhi\tworld\n"                         // duplicate keyword, file order kept
    "zzempty\t\"\"\n"                       // empty phrase: a record the loader keeps
    "zzquote\t\"  a b  \"\n"                // quoted value with inner spaces preserved
    "zzescape\t\"a\\tb\"\n"                 // escaped tab inside a quoted value
    "zzu3000\ttrail\xe3\x80\x80\n"          // U+3000 at the line end is not whitespace
    "zz\xe3\x80\x80key\tnarrow\n"           // U+3000 inside a keyword is not a separator
    "zzbadkey\n"                            // no separating whitespace: skipped
    "zzbad\xff\tx\n"                        // invalid UTF-8: skipped
    "\n";                                   // blank: skipped

const std::vector<QuickPhraseEntry> &fixture_entries() {
  static const std::vector<QuickPhraseEntry> entries{
      {"zzhi", "hello"}, {"zzhi", "world"}, {"zzempty", ""},
      {"zzquote", "  a b  "}, {"zzescape", "a\tb"}, {"zzu3000", "trail\xe3\x80\x80"},
      {"zz\xe3\x80\x80" "key", "narrow"}};
  return entries;
}

// One key stimulus scenario, identical in shape to the engine tests that already drive
// this backend.
class Scenario {
public:
  Scenario(Backend &backend, std::uint64_t context) : backend_(&backend), binding_{context, 1, 1} {
    require(backend.bind(binding_), "fixture bind failed");
  }
  ~Scenario() { backend_->unbind(binding_); }
  Scenario(const Scenario &) = delete;
  Scenario &operator=(const Scenario &) = delete;

  BackendBatch type(const std::string &text) {
    BackendBatch batch{};
    for (char character : text) {
      batch = send(BackendStimulus::Type::Character, character);
    }
    return batch;
  }
  BackendBatch key(BackendStimulus::Type type) { return send(type, '\0'); }
  BackendBatch send(BackendStimulus::Type type, char character) {
    BackendStimulus stimulus{binding_, next_++, type, character};
    return backend_->send(stimulus);
  }

private:
  Backend *backend_;
  Binding binding_;
  std::uint64_t next_ = 1;
};

bool consumed(const BackendBatch &batch) {
  return batch.disposition == BackendBatch::Disposition::Consumed;
}

std::string last_preedit(const BackendBatch &batch) {
  std::string text;
  for (const auto &operation : batch.operations) {
    if (operation.type == BackendOperation::Type::SetPreedit) {
      text = operation.text;
    }
  }
  return text;
}

std::optional<CandidatePage> last_page(const BackendBatch &batch) {
  std::optional<CandidatePage> page;
  for (const auto &operation : batch.operations) {
    if (operation.type == BackendOperation::Type::CandidateSnapshot && operation.page) {
      page = *operation.page;
    }
  }
  return page;
}

std::vector<std::pair<std::string, std::string>> visible_candidates(const BackendBatch &batch) {
  std::vector<std::pair<std::string, std::string>> candidates;
  if (const auto page = last_page(batch)) {
    for (const auto &entry : page->entries) {
      if (!entry.placeholder) {
        candidates.emplace_back(entry.text, entry.comment);
      }
    }
  }
  return candidates;
}

std::vector<std::string> commits(const BackendBatch &batch) {
  std::vector<std::string> committed;
  for (const auto &operation : batch.operations) {
    if (operation.type == BackendOperation::Type::CommitText) {
      committed.push_back(operation.text);
    }
  }
  return committed;
}

// The engine offers candidates for a non-empty word only (QuickPhraseTempMode::updateUI
// appends `if (!word.empty())`), so the expected candidate list is the reader's records
// with a non-empty phrase, in file order.
std::vector<std::pair<std::string, std::string>> expected_candidates(
    const std::vector<QuickPhraseEntry> &entries, const std::string &keyword) {
  std::vector<std::pair<std::string, std::string>> expected;
  for (const auto &entry : entries) {
    if (entry.keyword == keyword && !entry.phrase.empty()) {
      expected.emplace_back(entry.phrase, entry.keyword);
    }
  }
  return expected;
}

// Drives one keyword through the engine's own v-mode: 'v' triggers quickphrase with the
// literal prefix, the keyword goes into the temp-mode buffer, and the last batch carries
// the candidate page. A Space press selects the cursor candidate (candidate.select ->
// commitString). Returns the number of differences and adds to `compared`.
int drive_keyword(Backend &backend, std::uint64_t context, const std::string &keyword,
                  const std::vector<QuickPhraseEntry> &entries, int &compared) {
  int differences = 0;
  Scenario scenario(backend, context);
  const auto trigger = scenario.send(BackendStimulus::Type::Character, 'v');
  check(consumed(trigger) && last_preedit(trigger) == "v",
        "the v trigger enters quickphrase temp mode (" + keyword + ")");
  const auto typed = scenario.type(keyword);
  check(consumed(typed) && last_preedit(typed) == "v" + keyword,
        "typing the keyword stays in temp mode (" + keyword + ")");

  const auto expected = expected_candidates(entries, keyword);
  const auto actual = visible_candidates(typed);
  if (actual.size() != expected.size()) {
    std::cerr << "FAIL candidate count for \"" << keyword << "\": engine " << actual.size()
              << ", reader " << expected.size() << '\n';
    ++differences;
  }
  const auto shared = std::min(actual.size(), expected.size());
  for (int index = 0; index < static_cast<int>(shared); ++index) {
    ++compared;
    if (actual[static_cast<std::size_t>(index)] != expected[static_cast<std::size_t>(index)]) {
      std::cerr << "FAIL candidate " << index << " for \"" << keyword << "\": engine \""
                << actual[static_cast<std::size_t>(index)].first << "\"/\""
                << actual[static_cast<std::size_t>(index)].second << "\", reader \""
                << expected[static_cast<std::size_t>(index)].first << "\"/\""
                << expected[static_cast<std::size_t>(index)].second << "\"\n";
      ++differences;
    }
  }

  const auto commit_batch = scenario.key(BackendStimulus::Type::Space);
  const auto committed = commits(commit_batch);
  ++compared;
  if (expected.empty()) {
    if (!committed.empty()) {
      std::cerr << "FAIL \"" << keyword << "\" has no reader candidate but the engine committed \""
                << committed.front() << "\"\n";
      ++differences;
    }
  } else if (committed.size() != 1 || committed.front() != expected.front().first) {
    std::cerr << "FAIL commit for \"" << keyword << "\": engine \""
              << (committed.empty() ? std::string() : committed.front()) << "\", reader \""
              << expected.front().first << "\"\n";
    ++differences;
  }
  return differences;
}

struct InstalledFile {
  std::string name;
  fs::path path;
  std::string hash;
  std::uint32_t entries = 0;
};

void prepare_profile() {
  // The test owns this profile: it removes only the files it is about to replace, inside
  // the directory the launcher named.
  std::error_code ec;
  fs::remove(main_file(), ec);
  fs::remove_all(sets_directory(), ec);
  fs::remove_all(backup_directory(), ec);
  fs::create_directories(sets_directory(), ec);
  fs::create_directories(user_config_root() / "conf", ec);
  // QuickPhraseConfig spells the spell provider off, so the fixture's keywords can only
  // ever come from the quickphrase files.
  write_text(user_config_root() / "conf" / "quickphrase.conf", "Spell=False\n");
  write_text(main_file(), fixture);
}

struct Evidence {
  int compared = 0;
  int differences = 0;
};

void run(Backend &backend, Evidence &evidence) {
  std::string error;

  // 1. The sets as the package installs them. The main set is the user's own copy because
  //    that is what this test wrote into the isolated profile.
  QuickPhraseSetList list;
  require(backend.settings_list_quick_phrase_sets(list, error) == SettingsStatus::Ok,
          "the set list is served");
  const auto *main = find_set(list, "QuickPhrase");
  check(main != nullptr && main->user_copy && !main->installed && main->enabled &&
            !main->toggleable,
        "the main set is the user's copy, enabled and not toggleable");
  check(main != nullptr &&
            main->entries == static_cast<std::uint32_t>(fixture_entries().size()),
        "the listed main set carries the fixture's record count");

  std::vector<InstalledFile> installed;
  for (const std::string name : {"emoji-eac", "emoji", "latex"}) {
    const auto *set = find_set(list, name);
    check(set != nullptr && set->installed && set->enabled && set->toggleable && !set->user_copy,
          "the shipped set " + name + " is installed, enabled and toggleable");
    const auto relative = fs::path("data") / "quickphrase.d" / (name + ".mb");
    const auto path =
        fcitx::StandardPaths::global().locate(fcitx::StandardPathsType::PkgData, relative);
    check(!path.empty() && !inside(user_data_root(), path),
          "the shipped set " + name + " resolves to the packaged file");
    std::uint32_t count = set != nullptr ? set->entries : 0;
    installed.push_back({name, path, sha256(path), count});
  }
  check(installed.size() == 3 && installed[0].entries == 1957 && installed[1].entries == 39 &&
            installed[2].entries == 394,
        "the shipped sets keep the measured record counts (1957, 39, 394)");

  // 2. The reader's view of the fixture. This is the left half of the consistency check.
  QuickPhraseSnapshot read;
  require(backend.settings_read_quick_phrase_set("QuickPhrase", read, error) == SettingsStatus::Ok,
          "the fixture is read through the Host reader");
  check(read.entries == fixture_entries(),
        "the reader keeps every record in file order, including the empty phrase");
  check(read.skipped_lines == 3, "the reader counts the three lines the loader rejects");
  check(read.noncanonical, "the reader reports the fixture's non-canonical layout");
  check(read.user_copy, "the effective source is the user's own copy");
  const auto fixture_revision = read.revision;
  check(fixture_revision.size() == 65 && fixture_revision.front() == 'U',
        "the fixture's revision is the user-copy SHA-256 token");

  // 3. The shipped sets are switched off through the product's own marker path before the
  //    engine comparison, so nothing but the fixture can answer a keyword.
  for (const auto &set : installed) {
    QuickPhraseSetList after;
    require(backend.settings_set_quick_phrase_set_enabled(set.name, false, after, error) ==
                SettingsStatus::Ok,
            "the shipped set " + set.name + " is disabled through the marker");
    const auto *reported = find_set(after, set.name);
    check(reported != nullptr && !reported->enabled,
          "the list reports " + set.name + " disabled");
    check(fs::exists(sets_directory() / (set.name + ".mb.disable")),
          "the user marker for " + set.name + " exists");
  }

  // 4. The hard consistency check: the same fixture bytes through the running pinned addon,
  //    observed through the public trigger and setBuffer path (pinyin v-mode), compared with
  //    the reader.
  {
    std::uint64_t context = 920;
    int before = evidence.differences;
    for (const std::string keyword : {"zzhi", "zzempty", "zzquote", "zzescape", "zzu3000",
                                      "zzbadkey"}) {
      evidence.differences += drive_keyword(backend, context++, keyword, read.entries,
                                            evidence.compared);
    }
    check(evidence.differences == before,
          "the reader and the running addon agree on every fixture keyword");
    std::cout << "consistency: " << evidence.compared << " comparisons for the fixture, 0 differences\n";
  }

  // 5. The writer's own output, read back through both paths in the same Host process.
  {
    QuickPhraseSnapshot saved;
    require(backend.settings_save_quick_phrase_set("QuickPhrase", fixture_revision, read.entries,
                                                   saved, error) == SettingsStatus::Ok,
            "the fixture is saved through the writer");
    check(saved.entries == fixture_entries() && saved.skipped_lines == 0 && !saved.noncanonical &&
              saved.user_copy && saved.revision.front() == 'U',
          "the writer returns the canonical user state");
    check(read_text(main_file()) ==
              "zzhi\thello\nzzhi\tworld\nzzempty\t\"\"\nzzquote\t\"  a b  \"\n"
              "zzescape\t\"a\\tb\"\nzzu3000\ttrail\xe3\x80\x80\n"
              "zz\xe3\x80\x80key\tnarrow\n",
          "the saved file is the tab-separated canonical form, empty phrase quoted");

    QuickPhraseSnapshot reread;
    require(backend.settings_read_quick_phrase_set("QuickPhrase", reread, error) ==
                SettingsStatus::Ok,
            "the writer's output is re-read");
    check(reread.entries == fixture_entries() && reread.skipped_lines == 0 &&
              !reread.noncanonical && reread.revision == saved.revision,
          "re-reading the writer's own output reproduces every record");
    int before = evidence.differences;
    std::uint64_t context = 940;
    for (const std::string keyword : {"zzhi", "zzquote", "zzu3000"}) {
      evidence.differences +=
          drive_keyword(backend, context++, keyword, reread.entries, evidence.compared);
    }
    check(evidence.differences == before,
          "the engine offers and commits the saved canonical file in the same process");
  }

  // 6. A disabled set's phrases stop being offered; enabling brings them back. This uses a
  //    real shipped keyword through the same trigger path.
  {
    const std::string keyword = "yawn";
    QuickPhraseSetList after;
    require(backend.settings_set_quick_phrase_set_enabled("emoji", true, after, error) ==
                SettingsStatus::Ok,
            "the emoji set is enabled for the typing check");
    {
      Scenario scenario(backend, 960);
      (void)scenario.send(BackendStimulus::Type::Character, 'v');
      const auto typed = scenario.type(keyword);
      const auto offered = visible_candidates(typed);
      check(!offered.empty() && offered.front().second == keyword,
            "an enabled set's phrases are offered through the trigger");
    }
    require(backend.settings_set_quick_phrase_set_enabled("emoji", false, after, error) ==
                SettingsStatus::Ok,
            "the emoji set is disabled again");
    {
      Scenario scenario(backend, 961);
      (void)scenario.send(BackendStimulus::Type::Character, 'v');
      const auto typed = scenario.type(keyword);
      check(visible_candidates(typed).empty(),
            "a disabled set's phrases are no longer offered");
    }
  }

  // 7. A conflict: the file changes after the draft's revision was taken.
  {
    QuickPhraseSnapshot current;
    require(backend.settings_read_quick_phrase_set("QuickPhrase", current, error) ==
                SettingsStatus::Ok,
            "the user file reads before the conflict test");
    write_text(main_file(), read_text(main_file()) + "external\tline\n");
    const auto external_hash = sha256(main_file());
    QuickPhraseSnapshot out;
    check(backend.settings_save_quick_phrase_set("QuickPhrase", current.revision, current.entries,
                                                  out, error) == SettingsStatus::Conflict,
          "a stale revision is refused as Conflict");
    check(sha256(main_file()) == external_hash, "the conflict attempt wrote nothing");
  }

  // 8. A locked user file makes the save fail as a bounded Error, with the bytes unchanged.
  {
    QuickPhraseSnapshot current;
    require(backend.settings_read_quick_phrase_set("QuickPhrase", current, error) ==
                SettingsStatus::Ok,
            "the user file reads before the locked-file test");
    const auto before = sha256(main_file());
    const auto handle = CreateFileW(main_file().c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    require(handle != INVALID_HANDLE_VALUE, "the user file can be held for the locked-file test");
    const auto started = std::chrono::steady_clock::now();
    QuickPhraseSnapshot out;
    const auto status = backend.settings_save_quick_phrase_set("QuickPhrase", current.revision,
                                                               current.entries, out, error);
    const auto elapsed = std::chrono::steady_clock::now() - started;
    CloseHandle(handle);
    check(status == SettingsStatus::Error, "a locked file is refused as an unsaved error");
    check(elapsed < std::chrono::seconds(10), "the refusal is bounded");
    check(sha256(main_file()) == before, "the locked-file attempt left the bytes unchanged");
  }

  // 9. Busy while a composition is live: the save is refused and nothing is written.
  {
    QuickPhraseSnapshot current;
    require(backend.settings_read_quick_phrase_set("QuickPhrase", current, error) ==
                SettingsStatus::Ok,
            "the user file reads before the Busy test");
    const auto before = sha256(main_file());
    {
      Scenario composing(backend, 970);
      (void)composing.type("nihao");
      QuickPhraseSnapshot out;
      check(backend.settings_save_quick_phrase_set("QuickPhrase", current.revision,
                                   {{"busy", "pending"}}, out, error) == SettingsStatus::Busy,
            "a save during a live composition is Busy");
      check(sha256(main_file()) == before, "the Busy answer wrote nothing");
      (void)composing.key(BackendStimulus::Type::Escape);
    }
    QuickPhraseSnapshot out;
    check(backend.settings_save_quick_phrase_set("QuickPhrase", current.revision,
                                                 {{"busy", "accepted"}}, out, error) ==
              SettingsStatus::Ok,
          "the same save succeeds after the composition ends");
  }

  // 10. Restore backs up in the redirected location and removes only the user copy; the
  //     newest five backups are kept.
  {
    QuickPhraseSnapshot restored;
    require(backend.settings_restore_quick_phrase_set("QuickPhrase", restored, error) ==
                SettingsStatus::Ok,
            "restore backs up and removes the user copy");
    check(!fs::exists(main_file()), "the user copy is gone");
    check(backup_count(backup_directory(), "QuickPhrase") == 1,
          "one backup is kept in the redirected backup directory");
    for (int round = 0; round < 6; ++round) {
      QuickPhraseSnapshot current;
      require(backend.settings_read_quick_phrase_set("QuickPhrase", current, error) ==
                  SettingsStatus::Ok,
              "round-trip reads the missing set");
      QuickPhraseSnapshot saved;
      require(backend.settings_save_quick_phrase_set(
                  "QuickPhrase", current.revision,
                  {{"ab", "round" + std::to_string(round)}}, saved, error) == SettingsStatus::Ok,
              "round-trip saves a user copy");
      QuickPhraseSnapshot again;
      require(backend.settings_restore_quick_phrase_set("QuickPhrase", again, error) ==
                  SettingsStatus::Ok,
              "round-trip restores the user copy");
    }
    check(backup_count(backup_directory(), "QuickPhrase") == 5,
          "backup retention keeps the newest five");
  }

  // 11. The largest shipped set is read and saved whole, without touching the package file.
  {
    const auto &largest = installed[0];
    QuickPhraseSnapshot current;
    require(backend.settings_read_quick_phrase_set(largest.name, current, error) ==
                SettingsStatus::Ok,
            "the largest shipped set is read");
    check(current.entries.size() == largest.entries && current.revision.front() == 'F' &&
              !current.user_copy,
          "it reads as the installed source with the measured record count");
    QuickPhraseSnapshot saved;
    require(backend.settings_save_quick_phrase_set(largest.name, current.revision, current.entries,
                                                   saved, error) == SettingsStatus::Ok,
            "the largest shipped set is saved whole");
    check(saved.entries == current.entries && saved.skipped_lines == 0 && !saved.noncanonical &&
              saved.user_copy,
          "the saved copy holds every record canonically");
    check(sha256(largest.path) == largest.hash, "the installed file is unchanged after the save");
    QuickPhraseSnapshot reread;
    require(backend.settings_read_quick_phrase_set(largest.name, reread, error) ==
                SettingsStatus::Ok,
            "the saved copy reads back");
    check(reread.entries == current.entries, "the round-trip preserves every record");
    QuickPhraseSnapshot restored;
    require(backend.settings_restore_quick_phrase_set(largest.name, restored, error) ==
                SettingsStatus::Ok,
            "restoring the copy falls back to the package set");
    check(restored.entries == current.entries && restored.revision.front() == 'F',
          "the package set is effective again");
    check(sha256(largest.path) == largest.hash, "the installed file is still unchanged");
  }

  // 12. Unknown names and the main set's missing marker are refused.
  {
    QuickPhraseSnapshot unknown;
    check(backend.settings_read_quick_phrase_set("no-such-set", unknown, error) ==
              SettingsStatus::Invalid,
          "an unknown set name is refused");
    QuickPhraseSetList current;
    check(backend.settings_set_quick_phrase_set_enabled("QuickPhrase", false, current, error) ==
              SettingsStatus::Invalid,
          "the main set has no disable marker and cannot be toggled");
  }

  // 13. The packaged sets were never written to.
  for (const auto &set : installed) {
    check(sha256(set.path) == set.hash,
          "the installed " + set.name + " file is byte-for-byte unchanged");
  }
}

} // namespace

int main() {
  const char *profile = std::getenv("FUSION_TEST_QUICKPHRASE_PROFILE");
  if (!profile) {
    std::cout << "SKIP quickphrase_editor: set FUSION_TEST_QUICKPHRASE_PROFILE to a throwaway "
                 "profile directory\n";
    return 0;
  }
  const auto root = fs::path(profile).lexically_normal();
  const auto data = user_data_root().lexically_normal();
  const auto config = user_config_root().lexically_normal();
  if (data.empty() || config.empty() || !inside(root, data) || !inside(root, config)) {
    std::cout << "SKIP quickphrase_editor: the profile must contain " << data.string() << " and "
              << config.string() << '\n';
    return 0;
  }
  try {
    prepare_profile();
    FcitxBackendOptions options;
    options.user_path = true;
    const auto backend = make_fcitx_backend(options);
    require(backend && backend->healthy(), "real backend not ready");
    Evidence evidence;
    run(*backend, evidence);
    if (failures != 0) {
      std::cerr << failures << " check(s) failed\n";
      return 1;
    }
    std::cout << "PASS quickphrase editor: fixture consistency (" << evidence.compared
              << " comparisons, " << evidence.differences << " differences), writer round-trip, "
                 "disabled set typing, conflict, locked file, Busy, backups, largest set\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
  }
}
