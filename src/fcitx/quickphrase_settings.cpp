#include "quickphrase_settings.hpp"

#include "file_ops.hpp"
#include "fusion/settings_protocol.hpp"
#include <fcitx-config/rawconfig.h>
#include <fcitx-utils/macros.h>
#include <fcitx-utils/standardpath.h>
#include <fcitx-utils/stringutils.h>
#include <fcitx-utils/utf8.h>
#include <fcitx/addoninstance.h>
#include <fcitx/addonmanager.h>
#include <fcitx/instance.h>

#include <algorithm>
#include <array>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <system_error>
#include <windows.h>
#include <bcrypt.h>

namespace fusion {
namespace {

namespace fs = std::filesystem;

constexpr auto data_type = fcitx::StandardPathsType::PkgData;
const fs::path main_relative = L"data/QuickPhrase.mb";
const fs::path sets_relative = L"data/quickphrase.d";
constexpr std::string_view main_name = "QuickPhrase";
const std::wstring mb_extension = L".mb";

// One set as both the protocol names it and the engine finds it. `effective` is the
// first file of the priority order that exists; `user_file` is where a save writes.
struct SetLocation {
  std::string name;
  std::string filename;
  bool d_set = false;
  fs::path user_root;
  fs::path user_file;
  fs::path effective;
  bool user_copy = false;
  bool installed = false;
};

struct ParsedSet {
  std::vector<QuickPhraseEntry> entries;
  std::uint32_t skipped = 0;
};

fs::path path_from_utf8(const std::string &text) {
  if (text.empty()) {
    return {};
  }
  const int wide_length = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                              static_cast<int>(text.size()), nullptr, 0);
  if (wide_length <= 0) {
    return {};
  }
  std::wstring wide(static_cast<std::size_t>(wide_length), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(),
                      wide_length);
  return fs::path(wide);
}

std::string utf8_of(const fs::path &path) {
  const auto text = path.u8string();
  return std::string(reinterpret_cast<const char *>(text.data()), text.size());
}

fs::path user_root() {
  const auto &user = fcitx::StandardPaths::global().userDirectory(data_type);
  return (!user.empty() && user.is_absolute()) ? user : fs::path();
}

std::vector<fs::path> roots() {
  std::vector<fs::path> result;
  for (const auto &directory : fcitx::StandardPaths::global().directories(data_type)) {
    result.push_back(directory);
  }
  return result;
}

std::optional<std::string> revision_for(char source, std::string_view bytes,
                                        std::string &error) {
  // The same rule as the custom phrase revision: the raw source bytes (with the
  // source path for an installed file) hashed, prefixed by which source it was.
  std::array<UCHAR, (ipc::quickphrase_revision_length - 1) / 2> digest{};
  if (bytes.size() > std::numeric_limits<ULONG>::max()) {
    error = "The quick phrase file is too large to read.";
    return std::nullopt;
  }
  BCRYPT_ALG_HANDLE algorithm = nullptr;
  if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
    error = "Could not initialize the quick phrase revision hash.";
    return std::nullopt;
  }
  const auto status = BCryptHash(algorithm, nullptr, 0,
                                 reinterpret_cast<PUCHAR>(const_cast<char *>(bytes.data())),
                                 static_cast<ULONG>(bytes.size()), digest.data(),
                                 static_cast<ULONG>(digest.size()));
  BCryptCloseAlgorithmProvider(algorithm, 0);
  if (status < 0) {
    error = "Could not compute the quick phrase revision hash.";
    return std::nullopt;
  }
  constexpr std::string_view hex = "0123456789abcdef";
  std::string revision(1, source);
  revision.reserve(ipc::quickphrase_revision_length);
  for (const auto byte : digest) {
    revision.push_back(hex[byte >> 4]);
    revision.push_back(hex[byte & 0xf]);
  }
  return revision;
}

std::optional<std::string> installed_revision(const fs::path &path, std::string_view bytes,
                                              std::string &error) {
  // Separate the source identifier from the source's raw bytes.
  const auto encoded_path = path.generic_u8string();
  std::string material(reinterpret_cast<const char *>(encoded_path.data()), encoded_path.size());
  material.push_back('\0');
  material += bytes;
  return revision_for('F', material, error);
}

enum class FileRead { Missing, Read, Error };

FileRead read_file(const fs::path &path, std::string &bytes, std::string &error) {
  std::error_code ec;
  const auto state = fs::status(path, ec);
  if (!fs::exists(state) && (!ec || ec == std::errc::no_such_file_or_directory)) {
    return FileRead::Missing;
  }
  if (!fs::is_regular_file(state) || ec) {
    error = "The quick phrase path could not be read as a file.";
    return FileRead::Error;
  }

  std::ifstream input(path, std::ios::binary);
  std::array<char, 8192> buffer{};
  while (input.read(buffer.data(), buffer.size()) || input.gcount() != 0) {
    bytes.append(buffer.data(), static_cast<std::size_t>(input.gcount()));
  }
  if (!input.eof() || input.bad()) {
    error = "The quick phrase file could not be read.";
    return FileRead::Error;
  }
  return FileRead::Read;
}

ParsedSet parse_set(std::string_view bytes) {
  // The pinned loader's rules (BuiltInQuickPhraseProvider::load at a7f2528), line by
  // line: trim only FCITX_WHITESPACE, require valid UTF-8, split at the first separator
  // and the first phrase byte, and decode the phrase with unescapeForValue. A line any
  // rule rejects is skipped and counted, never half-applied.
  ParsedSet result;
  std::size_t begin = 0;
  while (begin < bytes.size()) {
    auto end = bytes.find('\n', begin);
    if (end == std::string_view::npos) {
      end = bytes.size();
    }
    const auto line = bytes.substr(begin, end - begin);
    begin = end + 1;

    const auto text = fcitx::stringutils::trimView(line);
    if (text.empty() || !fcitx::utf8::validate(text)) {
      ++result.skipped;
      continue;
    }
    const auto separator = text.find_first_of(FCITX_WHITESPACE);
    if (separator == std::string_view::npos) {
      ++result.skipped;
      continue;
    }
    const auto phrase_start = text.find_first_not_of(FCITX_WHITESPACE, separator);
    if (phrase_start == std::string_view::npos) {
      ++result.skipped;
      continue;
    }
    auto phrase = fcitx::stringutils::unescapeForValue(text.substr(phrase_start));
    if (!phrase) {
      ++result.skipped;
      continue;
    }
    result.entries.push_back({std::string(text.substr(0, separator)), std::move(*phrase)});
  }
  return result;
}

bool valid_entry(const QuickPhraseEntry &entry) {
  return !entry.keyword.empty() && entry.keyword.find('\0') == std::string::npos &&
         entry.phrase.find('\0') == std::string::npos && fcitx::utf8::validate(entry.keyword) &&
         fcitx::utf8::validate(entry.phrase) &&
         entry.keyword.find_first_of(FCITX_WHITESPACE) == std::string::npos;
}

std::string serialize_set(const std::vector<QuickPhraseEntry> &entries) {
  // Tab-separated by construction. An empty phrase is written quoted, because a bare
  // empty value would leave the line without a phrase and the loader would skip it.
  std::string bytes;
  for (const auto &entry : entries) {
    bytes += entry.keyword;
    bytes.push_back('\t');
    if (entry.phrase.empty()) {
      bytes += "\"\"";
    } else {
      bytes += fcitx::stringutils::escapeForValue(entry.phrase);
    }
    bytes.push_back('\n');
  }
  return bytes;
}

bool fits_reply(const QuickPhraseSnapshot &snapshot) {
  auto payload = ipc::serialize_settings_status(SettingsStatus::Ok, {});
  return ipc::write_quick_phrase_snapshot(payload, snapshot);
}

FileRead read_effective(const SetLocation &set, std::string &bytes, std::string &revision,
                        std::string &error) {
  bytes.clear();
  if (!set.effective.empty()) {
    const auto read = read_file(set.effective, bytes, error);
    if (read == FileRead::Error) {
      return FileRead::Error;
    }
    std::optional<std::string> token;
    if (read == FileRead::Read) {
      token = set.user_copy ? revision_for('U', bytes, error)
                            : installed_revision(set.effective, bytes, error);
    } else {
      token = revision_for('M', "", error);
    }
    if (!token) {
      return FileRead::Error;
    }
    revision = std::move(*token);
    return read;
  }
  auto token = revision_for('M', "", error);
  if (!token) {
    return FileRead::Error;
  }
  revision = std::move(*token);
  return FileRead::Missing;
}

fs::path first_existing(const fs::path &relative) {
  for (const auto &root : roots()) {
    std::error_code ec;
    const auto candidate = root / relative;
    if (fs::is_regular_file(candidate, ec) && !ec) {
      return candidate;
    }
  }
  return {};
}

bool installed_copy(const fs::path &relative) {
  const auto user = user_root();
  for (const auto &root : roots()) {
    if (!user.empty() && root == user) {
      continue;
    }
    std::error_code ec;
    if (fs::is_regular_file(root / relative, ec) && !ec) {
      return true;
    }
  }
  return false;
}

SetLocation main_set() {
  SetLocation set;
  set.name = std::string(main_name);
  set.filename = "QuickPhrase.mb";
  set.user_root = user_root();
  if (!set.user_root.empty()) {
    set.user_file = set.user_root / main_relative;
  }
  set.effective = first_existing(main_relative);
  set.user_copy = !set.user_file.empty() && set.effective == set.user_file;
  set.installed = installed_copy(main_relative);
  return set;
}

// Enumerate `data/quickphrase.d/*.mb` the way the pinned loader's locate() does: every
// root in priority order, the same file name only once (the user copy wins), sorted by
// file name because that is the order the loader iterates its map in.
std::vector<SetLocation> d_sets() {
  const auto user = user_root();
  const auto directories = roots();
  struct Found {
    std::string filename;
    fs::path path;
    bool user_copy = false;
    bool installed = false;
  };
  std::vector<Found> found;
  std::map<std::string, std::size_t> by_name;
  for (const auto &root : directories) {
    std::error_code ec;
    fs::directory_iterator iterator(root / sets_relative, ec);
    if (ec) {
      continue;
    }
    for (; iterator != fs::directory_iterator(); iterator.increment(ec)) {
      if (ec) {
        break;
      }
      const auto &path = iterator->path();
      if (path.extension() != mb_extension) {
        continue;
      }
      std::error_code type_error;
      if (!iterator->is_regular_file(type_error) || type_error) {
        continue;
      }
      const auto filename = utf8_of(path.filename());
      if (const auto existing = by_name.find(filename); existing != by_name.end()) {
        if (user.empty() || root != user) {
          found[existing->second].installed = true;
        }
        continue;
      }
      by_name.emplace(filename, found.size());
      found.push_back({filename, path, !user.empty() && root == user, user.empty() || root != user});
    }
  }
  std::ranges::sort(found, {}, &Found::filename);

  std::vector<SetLocation> sets;
  std::set<std::string> names{std::string(main_name)};
  for (const auto &file : found) {
    SetLocation set;
    set.d_set = true;
    set.filename = file.filename;
    set.user_root = user;
    const auto wide_name = path_from_utf8(file.filename);
    if (!set.user_root.empty() && !wide_name.empty()) {
      set.user_file = set.user_root / sets_relative / wide_name;
    }
    set.effective = file.path;
    set.user_copy = file.user_copy;
    set.installed = file.installed;

    // The protocol name is the file stem. A stem that would collide with the main set
    // (or, degenerately, with another set) falls back to the unique file name.
    const auto stem = wide_name.empty() ? std::string() : utf8_of(wide_name.stem());
    const auto base = (!stem.empty() && stem != std::string(main_name)) ? stem : file.filename;
    auto name = base;
    for (unsigned suffix = 2; !names.insert(name).second; ++suffix) {
      name = base + " #" + std::to_string(suffix);
    }
    set.name = std::move(name);
    sets.push_back(std::move(set));
  }
  return sets;
}

std::vector<SetLocation> all_sets() {
  auto sets = d_sets();
  sets.insert(sets.begin(), main_set());
  return sets;
}

std::optional<SetLocation> locate_set(const std::string &name, std::string &error) {
  for (auto &set : all_sets()) {
    if (set.name == name) {
      return std::move(set);
    }
  }
  error = "No quick phrase set named \"" + name + "\" is available.";
  return std::nullopt;
}

bool marker_exists(const std::string &filename) {
  const auto wide = path_from_utf8(filename + ".disable");
  if (wide.empty()) {
    return false;
  }
  for (const auto &root : roots()) {
    std::error_code ec;
    if (fs::exists(root / sets_relative / wide, ec) && !ec) {
      return true;
    }
  }
  return false;
}

SettingsStatus snapshot_for(const SetLocation &set, QuickPhraseSnapshot &snapshot,
                            std::string &error) {
  std::string bytes;
  std::string revision;
  const auto read = read_effective(set, bytes, revision, error);
  if (read == FileRead::Error) {
    return SettingsStatus::Error;
  }
  auto parsed = parse_set(bytes);
  snapshot.revision = std::move(revision);
  snapshot.entries = std::move(parsed.entries);
  snapshot.skipped_lines = parsed.skipped;
  snapshot.noncanonical = bytes != serialize_set(snapshot.entries);
  snapshot.user_copy = read == FileRead::Read && set.user_copy;
  if (!fits_reply(snapshot)) {
    error = "The quick phrase list exceeds the settings payload bound.";
    return SettingsStatus::Invalid;
  }
  return SettingsStatus::Ok;
}

SettingsStatus reload_quick_phrases(fcitx::Instance &instance, std::string &error) {
  auto *addon = instance.addonManager().addon("quickphrase", true);
  if (!addon) {
    error = "The quick phrase addon is not available in this Host.";
    return SettingsStatus::Error;
  }
  addon->setSubConfig("editor", fcitx::RawConfig{});
  return SettingsStatus::Ok;
}

// Create a unique non-phrase file in the target directory. Only remove our own file.
class StagedQuickPhrase {
public:
  StagedQuickPhrase() = default;
  StagedQuickPhrase(const StagedQuickPhrase &) = delete;
  StagedQuickPhrase &operator=(const StagedQuickPhrase &) = delete;
  ~StagedQuickPhrase() {
    if (!path.empty()) {
      std::error_code ignored;
      fs::remove(path, ignored);
    }
  }

  bool write(const fs::path &directory, std::string_view bytes, std::string &error) {
    std::error_code ec;
    fs::create_directories(directory, ec);
    if (ec) {
      error = "The user quick phrase directory could not be created.";
      return false;
    }

    std::array<UCHAR, 16> random{};
    if (BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
      error = "Could not allocate a staging name for quick phrases.";
      return false;
    }
    constexpr std::wstring_view hex = L"0123456789abcdef";
    std::wstring name = L"fusion-quickphrase-";
    for (const auto byte : random) {
      name.push_back(hex[byte >> 4]);
      name.push_back(hex[byte & 0xf]);
    }
    const auto candidate = directory / (name + L".tmp");
    const auto handle = CreateFileW(candidate.c_str(), GENERIC_WRITE, 0, nullptr,
                                    CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
      error = "The temporary quick phrase file could not be created.";
      return false;
    }
    path = candidate;
    DWORD written = 0;
    const auto ok = WriteFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &written,
                              nullptr);
    const auto closed = CloseHandle(handle);
    if (!ok || written != bytes.size() || !closed) {
      error = "The temporary quick phrase file could not be written and closed.";
      return false;
    }
    return true;
  }

  fs::path path;
};

std::optional<fs::path> backup_directory(std::string &error) {
  // The Settings-owned backup root the product documents, resolved from the environment
  // so an isolated run can redirect it the same way the rest of the Host is redirected.
  const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
  if (size == 0) {
    error = "The local application data directory is not available.";
    return std::nullopt;
  }
  std::wstring value(static_cast<std::size_t>(size), L'\0');
  const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", value.data(), size);
  if (length == 0 || length >= size) {
    error = "The local application data directory could not be read.";
    return std::nullopt;
  }
  value.resize(length);
  return fs::path(value) / L"fusion-settings" / L"backups" / L"quickphrase";
}

std::wstring backup_timestamp() {
  SYSTEMTIME now{};
  GetLocalTime(&now);
  wchar_t buffer[32]{};
  std::swprintf(buffer, 32, L"%04u%02u%02u-%02u%02u%02u-%03u", now.wYear,
                now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);
  return buffer;
}

bool write_backup(const fs::path &directory, const std::string &set_name,
                  std::string_view bytes, std::string &error) {
  // The set name reaches a file name, so a name that could address another directory is
  // refused here rather than joined. Enumerated names never contain one.
  if (set_name.empty() || set_name.find_first_of("\\/:") != std::string::npos) {
    error = "The quick phrase set name cannot be used in a backup file name.";
    return false;
  }
  const auto stem = path_from_utf8(set_name);
  if (stem.empty()) {
    error = "The quick phrase set name cannot be used in a backup file name.";
    return false;
  }
  std::error_code ec;
  fs::create_directories(directory, ec);
  if (ec) {
    error = "The quick phrase backup directory could not be created.";
    return false;
  }

  const auto stamp = backup_timestamp();
  for (unsigned attempt = 0; attempt < 10; ++attempt) {
    std::wstring filename = stem.wstring() + L"." + stamp;
    if (attempt != 0) {
      filename += L"-" + std::to_wstring(attempt);
    }
    filename += L".bak";
    const auto candidate = directory / filename;
    const auto handle = CreateFileW(candidate.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
      const DWORD reason = GetLastError();
      if (reason == ERROR_FILE_EXISTS || reason == ERROR_ALREADY_EXISTS) {
        continue;
      }
      error = "The quick phrase backup could not be created.";
      return false;
    }
    DWORD written = 0;
    const auto ok =
        WriteFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
    const auto closed = CloseHandle(handle);
    if (!ok || written != bytes.size() || !closed) {
      error = "The quick phrase backup could not be written and closed.";
      return false;
    }
    return true;
  }
  error = "A unique quick phrase backup name could not be allocated.";
  return false;
}

bool all_digits(std::wstring_view text) {
  return !text.empty() && std::ranges::all_of(text, [](wchar_t c) {
    return c >= L'0' && c <= L'9';
  });
}

// A backup of this exact set: the set stem, ".", an eight-six-three digit stamp, an
// optional "-<attempt>" and ".bak". The stamp shape matters: the set "foo" must not
// prune the backups of a set named "foo.bar", whose names also start with "foo.".
bool is_backup_of(std::wstring_view stem, std::wstring_view filename) {
  constexpr std::wstring_view suffix = L".bak";
  if (!filename.starts_with(stem) || !filename.ends_with(suffix)) {
    return false;
  }
  filename.remove_prefix(stem.size());
  filename.remove_suffix(suffix.size());
  if (!filename.starts_with(L".")) {
    return false;
  }
  filename.remove_prefix(1);
  const auto take_digits = [&filename](std::size_t count) {
    if (filename.size() < count || !all_digits(filename.substr(0, count))) {
      return false;
    }
    filename.remove_prefix(count);
    return true;
  };
  const auto take_dash = [&filename]() {
    if (!filename.starts_with(L"-")) {
      return false;
    }
    filename.remove_prefix(1);
    return true;
  };
  if (!take_digits(8) || !take_dash() || !take_digits(6) || !take_dash() || !take_digits(3)) {
    return false;
  }
  return filename.empty() || (take_dash() && all_digits(filename));
}

// Keep the newest five backups of this set; the others are removed as housekeeping.
void prune_backups(const fs::path &directory, const std::string &set_name) {
  const auto stem = path_from_utf8(set_name);
  if (stem.empty()) {
    return;
  }
  const auto stem_text = stem.wstring();
  std::vector<std::wstring> names;
  std::error_code ec;
  fs::directory_iterator iterator(directory, ec);
  if (ec) {
    return;
  }
  for (; iterator != fs::directory_iterator(); iterator.increment(ec)) {
    if (ec) {
      break;
    }
    const auto filename = iterator->path().filename().wstring();
    if (is_backup_of(stem_text, filename)) {
      names.push_back(filename);
    }
  }
  std::ranges::sort(names);
  for (std::size_t index = 0; index + 5 < names.size(); ++index) {
    std::error_code remove_error;
    fs::remove(directory / names[index], remove_error);
  }
}

ReplaceGuard revision_guard(const SetLocation &set, const std::string &revision,
                            const char *changed) {
  return [&set, revision, changed](std::string &message) {
    std::string bytes;
    std::string current;
    const auto read = read_effective(set, bytes, current, message);
    if (read == FileRead::Error) {
      return SettingsStatus::Error;
    }
    if (current != revision) {
      message = changed;
      return SettingsStatus::Conflict;
    }
    return SettingsStatus::Ok;
  };
}

} // namespace

SettingsStatus list_quick_phrase_sets(QuickPhraseSetList &list, std::string &error) {
  QuickPhraseSetList result;
  for (const auto &set : all_sets()) {
    QuickPhraseSet entry;
    entry.name = set.name;
    entry.user_copy = set.user_copy;
    entry.installed = set.installed;
    entry.enabled = !set.d_set || !marker_exists(set.filename);
    entry.toggleable = set.d_set;

    std::string bytes;
    std::string revision;
    if (read_effective(set, bytes, revision, error) == FileRead::Error) {
      return SettingsStatus::Error;
    }
    entry.entries = static_cast<std::uint32_t>(parse_set(bytes).entries.size());
    result.sets.push_back(std::move(entry));
  }
  list = std::move(result);
  return SettingsStatus::Ok;
}

SettingsStatus read_quick_phrase_set(const std::string &name, QuickPhraseSnapshot &snapshot,
                                     std::string &error) {
  auto set = locate_set(name, error);
  if (!set) {
    return SettingsStatus::Invalid;
  }
  return snapshot_for(*set, snapshot, error);
}

SettingsStatus save_quick_phrase_set(fcitx::Instance &instance, const std::string &name,
                                     const std::string &revision,
                                     const std::vector<QuickPhraseEntry> &entries,
                                     std::chrono::milliseconds retry_budget,
                                     QuickPhraseSnapshot &snapshot, std::string &error) {
  auto set = locate_set(name, error);
  if (!set) {
    return SettingsStatus::Invalid;
  }
  std::string bytes;
  std::string current;
  const auto read = read_effective(*set, bytes, current, error);
  if (read == FileRead::Error) {
    return SettingsStatus::Error;
  }
  if (current != revision) {
    error = "The quick phrase file changed. Reload before saving.";
    return SettingsStatus::Conflict;
  }
  if (set->user_file.empty()) {
    error = "The Host could not confirm a writable user quick phrase path.";
    return SettingsStatus::Error;
  }
  if (!std::ranges::all_of(entries, valid_entry)) {
    error = "The quick phrase request contains an invalid entry.";
    return SettingsStatus::Invalid;
  }

  const auto serialized = serialize_set(entries);
  const auto reparsed = parse_set(serialized);
  if (reparsed.entries != entries || reparsed.skipped != 0) {
    error = "The quick phrase format could not preserve every submitted entry.";
    return SettingsStatus::Invalid;
  }
  auto new_revision = revision_for('U', serialized, error);
  if (!new_revision) {
    return SettingsStatus::Error;
  }
  snapshot = {std::move(*new_revision), entries, 0, false, true};
  if (!fits_reply(snapshot)) {
    error = "The quick phrase list exceeds the settings payload bound.";
    return SettingsStatus::Invalid;
  }

  if (instance.addonManager().addon("quickphrase", true) == nullptr) {
    error = "The quick phrase addon is not available in this Host.";
    return SettingsStatus::Error;
  }

  const auto guard = revision_guard(*set, revision, "The quick phrase file changed. Reload before saving.");
  StagedQuickPhrase staged;
  if (!staged.write(set->user_file.parent_path(), serialized, error)) {
    return SettingsStatus::Error;
  }
  const auto status = replace_settings_file(staged.path, set->user_file, set->user_copy,
                                            retry_budget, guard,
                                            "The quick phrase file could not be replaced: ", error);
  if (status != SettingsStatus::Ok) {
    return status;
  }
  staged.path.clear(); // the temporary name no longer belongs to this operation

  std::string reload_error;
  bool reloaded = false;
  try {
    reloaded = reload_quick_phrases(instance, reload_error) == SettingsStatus::Ok;
  } catch (...) {
    // The rename already happened. The client must reconcile the result by reading.
  }
  auto saved = locate_set(name, error);
  if (saved) {
    QuickPhraseSnapshot confirmed;
    std::string confirm_error;
    if (snapshot_for(*saved, confirmed, confirm_error) == SettingsStatus::Ok &&
        confirmed.revision == snapshot.revision) {
      if (reloaded) {
        return SettingsStatus::Ok;
      }
      error = "The quick phrase file was saved, but the engine could not reload: " + reload_error;
      return SettingsStatus::Indeterminate;
    }
  }
  error = "The Host could not confirm the quick phrase result after saving. Reload before retrying.";
  return SettingsStatus::Indeterminate;
}

SettingsStatus restore_quick_phrase_set(fcitx::Instance &instance, const std::string &name,
                                        std::chrono::milliseconds retry_budget,
                                        QuickPhraseSnapshot &snapshot, std::string &error) {
  auto set = locate_set(name, error);
  if (!set) {
    return SettingsStatus::Invalid;
  }
  std::string bytes;
  std::string revision;
  const auto read = read_effective(*set, bytes, revision, error);
  if (read == FileRead::Error) {
    return SettingsStatus::Error;
  }
  if (read != FileRead::Read || !set->user_copy) {
    // There is no user copy to restore: the installed (or missing) source already applies.
    return snapshot_for(*set, snapshot, error);
  }

  fs::path directory;
  if (const auto resolved = backup_directory(error); resolved) {
    directory = *resolved;
  } else {
    return SettingsStatus::Error;
  }
  if (!write_backup(directory, set->name, bytes, error)) {
    return SettingsStatus::Error;
  }
  prune_backups(directory, set->name);

  const auto guard =
      revision_guard(*set, revision, "The quick phrase file changed. Reload before restoring.");
  const auto removed = delete_settings_file(set->user_file, retry_budget, guard,
                                            "The quick phrase file could not be removed: ", error);
  if (removed != SettingsStatus::Ok) {
    return removed;
  }

  std::string reload_error;
  bool reloaded = false;
  try {
    reloaded = reload_quick_phrases(instance, reload_error) == SettingsStatus::Ok;
  } catch (...) {
  }
  if (!reloaded) {
    error = "The quick phrase set was restored, but the engine could not reload: " + reload_error;
    return SettingsStatus::Indeterminate;
  }
  auto restored = locate_set(name, error);
  if (!restored) {
    error = "The Host could not confirm the quick phrase result after restoring. Reload.";
    return SettingsStatus::Indeterminate;
  }
  return snapshot_for(*restored, snapshot, error);
}

SettingsStatus set_quick_phrase_set_enabled(fcitx::Instance &instance, const std::string &name,
                                            bool enabled, QuickPhraseSetList &list,
                                            std::string &error) {
  auto set = locate_set(name, error);
  if (!set) {
    return SettingsStatus::Invalid;
  }
  if (!set->d_set) {
    error = "The main quick phrase file has no disable marker and cannot be toggled.";
    return SettingsStatus::Invalid;
  }
  if (marker_exists(set->filename) ==
      !enabled) { // the marker already matches the request: nothing changes
    return list_quick_phrase_sets(list, error);
  }
  if (set->user_root.empty()) {
    error = "The Host could not confirm a writable user quick phrase directory.";
    return SettingsStatus::Error;
  }
  const auto marker =
      set->user_root / sets_relative / path_from_utf8(set->filename + ".disable");
  if (marker.empty() || marker.filename().empty()) {
    error = "The disable marker path could not be built.";
    return SettingsStatus::Error;
  }

  if (enabled) {
    // Enabling removes the user's own marker. A marker in a read-only root would keep the
    // set disabled, and the list returned below then honestly shows it that way.
    std::error_code ec;
    fs::remove(marker, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) {
      error = "The disable marker could not be removed: " + ec.message();
      return SettingsStatus::Error;
    }
  } else {
    std::error_code ec;
    fs::create_directories(marker.parent_path(), ec);
    if (ec) {
      error = "The user quick phrase directory could not be created.";
      return SettingsStatus::Error;
    }
    const auto handle = CreateFileW(marker.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle != INVALID_HANDLE_VALUE) {
      CloseHandle(handle);
    } else if (const DWORD reason = GetLastError();
               reason != ERROR_FILE_EXISTS && reason != ERROR_ALREADY_EXISTS) {
      error = "The disable marker could not be written.";
      return SettingsStatus::Error;
    }
  }

  std::string reload_error;
  bool reloaded = false;
  try {
    reloaded = reload_quick_phrases(instance, reload_error) == SettingsStatus::Ok;
  } catch (...) {
  }
  if (!reloaded) {
    error = std::string("The quick phrase set was ") + (enabled ? "enabled" : "disabled") +
            ", but the engine could not reload: " + reload_error;
    return SettingsStatus::Indeterminate;
  }
  return list_quick_phrase_sets(list, error);
}

} // namespace fusion
