#include "custom_phrase_settings.hpp"

#include "file_ops.hpp"
#include "fusion/settings_protocol.hpp"
#include <Fcitx5/Pinyin/customphrase.h>
#include <fcitx-config/rawconfig.h>
#include <fcitx-utils/standardpath.h>
#include <fcitx-utils/utf8.h>
#include <fcitx/addoninstance.h>
#include <fcitx/addonmanager.h>
#include <fcitx/instance.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <sstream>
#include <system_error>
#include <windows.h>
#include <bcrypt.h>

namespace fusion {
namespace {

namespace fs = std::filesystem;

constexpr auto data_type = fcitx::StandardPathsType::PkgData;
const fs::path relative_file = L"pinyin/customphrase";

struct PhraseFile {
  fs::path target;
  std::string revision;
  std::string bytes;
  bool user_file = false;
};

std::optional<std::string> revision_for(char source, std::string_view bytes,
                                        std::string &error) {
  // The user-file case hashes its raw bytes. A prefix distinguishes a missing user
  // file (with or without a fallback) even when its effective contents are empty.
  std::array<UCHAR, (ipc::custom_phrase_revision_length - 1) / 2> digest{};
  if (bytes.size() > std::numeric_limits<ULONG>::max()) {
    error = "The custom phrase file is too large to read.";
    return std::nullopt;
  }
  BCRYPT_ALG_HANDLE algorithm = nullptr;
  if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
    error = "Could not initialize the custom phrase revision hash.";
    return std::nullopt;
  }
  const auto status = BCryptHash(algorithm, nullptr, 0,
                                 reinterpret_cast<PUCHAR>(const_cast<char *>(bytes.data())),
                                 static_cast<ULONG>(bytes.size()), digest.data(),
                                 static_cast<ULONG>(digest.size()));
  BCryptCloseAlgorithmProvider(algorithm, 0);
  if (status < 0) {
    error = "Could not compute the custom phrase revision hash.";
    return std::nullopt;
  }
  constexpr std::string_view hex = "0123456789abcdef";
  std::string revision(1, source);
  revision.reserve(ipc::custom_phrase_revision_length);
  for (const auto byte : digest) {
    revision.push_back(hex[byte >> 4]);
    revision.push_back(hex[byte & 0xf]);
  }
  return revision;
}

enum class FileRead { Missing, Read, Error };

FileRead read_file(const fs::path &path, std::string &bytes, std::string &error) {
  std::error_code ec;
  const auto state = fs::status(path, ec);
  if (!fs::exists(state) && (!ec || ec == std::errc::no_such_file_or_directory)) {
    return FileRead::Missing;
  }
  if (!fs::is_regular_file(state) || ec) {
    error = "The custom phrase path could not be read as a file.";
    return FileRead::Error;
  }

  std::ifstream input(path, std::ios::binary);
  std::array<char, 8192> buffer{};
  while (input.read(buffer.data(), buffer.size()) || input.gcount() != 0) {
    bytes.append(buffer.data(), static_cast<std::size_t>(input.gcount()));
  }
  if (!input.eof() || input.bad()) {
    error = "The custom phrase file could not be read.";
    return FileRead::Error;
  }
  return FileRead::Read;
}

std::optional<PhraseFile> read_effective_file(std::string &error) {
  const auto &paths = fcitx::StandardPaths::global();
  PhraseFile file;
  const auto &user = paths.userDirectory(data_type);
  if (!user.empty() && user.is_absolute()) {
    file.target = user / relative_file;
  }

  for (const auto &directory : paths.directories(data_type)) {
    const auto path = directory / relative_file;
    const auto read = read_file(path, file.bytes, error);
    if (read == FileRead::Missing) {
      continue;
    }
    if (read == FileRead::Error) {
      return std::nullopt;
    }
    file.user_file = path == file.target;
    if (file.user_file) {
      auto revision = revision_for('U', file.bytes, error);
      if (!revision) {
        return std::nullopt;
      }
      file.revision = std::move(*revision);
    } else {
      // Separate the source identifier from the source's raw bytes.
      const auto encoded_path = path.generic_u8string();
      std::string material(reinterpret_cast<const char *>(encoded_path.data()), encoded_path.size());
      material.push_back('\0');
      material += file.bytes;
      auto revision = revision_for('F', material, error);
      if (!revision) {
        return std::nullopt;
      }
      file.revision = std::move(*revision);
    }
    return file;
  }

  auto revision = revision_for('M', "", error);
  if (!revision) {
    return std::nullopt;
  }
  file.revision = std::move(*revision);
  return file;
}

bool valid_row(const CustomPhraseRow &row) {
  const auto is_letter = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
  };
  return !row.key.empty() && std::ranges::all_of(row.key, is_letter) &&
         row.order > 0 && row.order <= static_cast<std::uint32_t>(std::numeric_limits<int>::max()) &&
         row.value.find('\0') == std::string::npos && fcitx::utf8::validate(row.value);
}

int signed_order(const CustomPhraseRow &row) {
  return row.enabled ? static_cast<int>(row.order) : -static_cast<int>(row.order);
}

std::vector<CustomPhraseRow> read_rows(fcitx::CustomPhraseDict &dict) {
  std::vector<CustomPhraseRow> rows;
  dict.foreach([&](const std::string &key, const std::vector<fcitx::CustomPhrase> &values) {
    for (const auto &phrase : values) {
      const auto order = phrase.order();
      rows.push_back({key, static_cast<std::uint32_t>(order < 0 ? -order : order),
                      phrase.value(), order > 0});
    }
  });
  return rows;
}

void parse(fcitx::CustomPhraseDict &dict, const std::string &bytes) {
  std::istringstream input(bytes);
  dict.load(input, true);
}

std::string serialize(const fcitx::CustomPhraseDict &dict) {
  std::ostringstream output;
  dict.save(output);
  return std::move(output).str();
}

bool fits_reply(const CustomPhraseSnapshot &snapshot) {
  auto payload = ipc::serialize_settings_status(SettingsStatus::Ok, {});
  return ipc::write_custom_phrase_snapshot(payload, snapshot);
}

// Create a unique non-phrase file in the target directory. Only remove our own file.
class StagedPhrase {
public:
  StagedPhrase() = default;
  StagedPhrase(const StagedPhrase &) = delete;
  StagedPhrase &operator=(const StagedPhrase &) = delete;
  ~StagedPhrase() {
    if (!path.empty()) {
      std::error_code ignored;
      fs::remove(path, ignored);
    }
  }

  bool write(const fs::path &directory, std::string_view bytes, std::string &error) {
    std::error_code ec;
    fs::create_directories(directory, ec);
    if (ec) {
      error = "The user custom phrase directory could not be created.";
      return false;
    }

    std::array<UCHAR, 16> random{};
    if (BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
      error = "Could not allocate a staging name for custom phrases.";
      return false;
    }
    constexpr std::wstring_view hex = L"0123456789abcdef";
    std::wstring name = L"fusion-customphrase-";
    for (const auto byte : random) {
      name.push_back(hex[byte >> 4]);
      name.push_back(hex[byte & 0xf]);
    }
    const auto candidate = directory / (name + L".tmp");
    const auto handle = CreateFileW(candidate.c_str(), GENERIC_WRITE, 0, nullptr,
                                    CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
      error = "The temporary custom phrase file could not be created.";
      return false;
    }
    path = candidate;
    DWORD written = 0;
    const auto ok = WriteFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &written,
                              nullptr);
    const auto closed = CloseHandle(handle);
    if (!ok || written != bytes.size() || !closed) {
      error = "The temporary custom phrase file could not be written and closed.";
      return false;
    }
    return true;
  }

  fs::path path;
};

} // namespace

SettingsStatus read_custom_phrases(CustomPhraseSnapshot &snapshot, std::string &error) {
  auto file = read_effective_file(error);
  if (!file) {
    return SettingsStatus::Error;
  }
  fcitx::CustomPhraseDict dictionary;
  parse(dictionary, file->bytes);
  auto rows = read_rows(dictionary);
  if (!std::ranges::all_of(rows, valid_row)) {
    error = "The custom phrase file contains an invalid phrase.";
    return SettingsStatus::Invalid;
  }
  snapshot = {std::move(file->revision), std::move(rows),
              file->user_file && file->bytes != serialize(dictionary)};
  if (!fits_reply(snapshot)) {
    error = "The custom phrase list exceeds the settings payload bound.";
    return SettingsStatus::Invalid;
  }
  return SettingsStatus::Ok;
}

SettingsStatus save_custom_phrases(fcitx::Instance &instance, const std::string &revision,
                                    const std::vector<CustomPhraseRow> &rows,
                                    std::chrono::milliseconds retry_budget,
                                    CustomPhraseSnapshot &snapshot, std::string &error) {
  const auto guard = [&](std::string &message) {
    const auto current = read_effective_file(message);
    if (!current) {
      return SettingsStatus::Error;
    }
    if (current->revision != revision) {
      message = "The custom phrase file changed. Reload before saving.";
      return SettingsStatus::Conflict;
    }
    return SettingsStatus::Ok;
  };
  const auto file = read_effective_file(error);
  if (!file) {
    return SettingsStatus::Error;
  }
  if (file->revision != revision) {
    error = "The custom phrase file changed. Reload before saving.";
    return SettingsStatus::Conflict;
  }
  if (file->target.empty()) {
    error = "The Host could not confirm a writable user custom phrase path.";
    return SettingsStatus::Error;
  }
  if (!std::ranges::all_of(rows, valid_row)) {
    error = "The custom phrase request contains an invalid phrase.";
    return SettingsStatus::Invalid;
  }

  auto ordered = rows;
  std::ranges::stable_sort(ordered, [](const auto &a, const auto &b) {
    if (a.key != b.key) {
      return a.key < b.key;
    }
    return signed_order(a) < signed_order(b);
  });

  fcitx::CustomPhraseDict dictionary;
  for (const auto &row : ordered) {
    dictionary.addPhrase(row.key, row.value, signed_order(row));
  }
  const auto bytes = serialize(dictionary);
  parse(dictionary, bytes);
  auto decoded = read_rows(dictionary);
  if (decoded != ordered) {
    error = "The pinned Pinyin format could not preserve every submitted custom phrase.";
    return SettingsStatus::Invalid;
  }
  auto new_revision = revision_for('U', bytes, error);
  if (!new_revision) {
    return SettingsStatus::Error;
  }
  snapshot = {std::move(*new_revision), std::move(decoded), false};
  if (!fits_reply(snapshot)) {
    error = "The custom phrase list exceeds the settings payload bound.";
    return SettingsStatus::Invalid;
  }

  auto *addon = instance.addonManager().addon("pinyin", true);
  if (!addon) {
    error = "The Pinyin addon is not available in this Host.";
    return SettingsStatus::Error;
  }

  StagedPhrase staged;
  if (!staged.write(file->target.parent_path(), bytes, error)) {
    return SettingsStatus::Error;
  }
  auto status = replace_settings_file(staged.path, file->target, file->user_file,
                                      retry_budget, guard,
                                      "The custom phrase file could not be replaced: ", error);
  if (status != SettingsStatus::Ok) {
    return status;
  }
  staged.path.clear(); // the temporary name no longer belongs to this operation
  try {
    addon->setSubConfig("customphrase", fcitx::RawConfig{});
    const auto saved = read_effective_file(error);
    if (saved && saved->revision == snapshot.revision) {
      return SettingsStatus::Ok;
    }
  } catch (...) {
    // The rename already happened. The client must reconcile the result by reading.
  }
  error = "The Host could not confirm the custom phrase result after replacement. Reload before retrying.";
  return SettingsStatus::Indeterminate;
}

} // namespace fusion
