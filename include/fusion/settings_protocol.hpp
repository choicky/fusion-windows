#pragma once

#include "fusion/ipc_protocol.hpp"
#include "fusion/settings.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace fusion::ipc {

// Every settings message is additive: a later version keeps the shape of the
// messages that already existed and only adds types. A Host therefore serves any
// client in [min, current] — a v1 client simply never sends the newer types — and
// a client requires a Host at least as new as itself, while a newer Host stays
// usable because it must keep the older messages intact.
//
// Version 3 added pinyin dictionary management. Version 4 adds structured custom phrases.
// Version 5 adds QuickPhrase set management. A v5 client requires a v5 Host (the handshake
// refuses a v4 Host with VersionMismatch); a v5 Host keeps serving v1-v4 messages and
// serves the new ones only after a v5 handshake.
// Version 6 adds application input policy and recent applications.
// Version 7 adds live backup and learned words.
inline constexpr std::uint32_t settings_api_version = 7;
inline constexpr std::uint32_t user_words_api_version = settings_api_version;
inline constexpr std::uint32_t save_personal_data_api_version = settings_api_version;
inline constexpr std::uint32_t application_api_version = 6;
inline constexpr char application_uri[] = "fcitx://config/fusion/applications";
inline constexpr char traditional_uri[] = "fcitx://config/addon/chttrans";
inline constexpr char recent_uri[] = "fcitx://config/fusion/recent";

inline SettingsValue application_update(const SettingsValue &expected, const SettingsValue &next) {
  auto update = SettingsValue::object();
  update.entries.emplace("Expected", expected);
  update.entries.emplace("Next", next);
  return update;
}

inline bool application_request(const std::string &uri) {
  return uri == application_uri || uri == recent_uri;
}
inline constexpr std::uint32_t settings_custom_phrases_api_version = 4;
inline constexpr std::uint32_t settings_quick_phrase_api_version = 5;
inline constexpr std::size_t max_custom_phrase_rows = 1024;
inline constexpr std::size_t custom_phrase_revision_length = 65;
// QuickPhrase bounds, set from the largest shipped set (emoji-eac.mb: 1,957 records,
// 40,280 bytes, longest keyword 45 bytes, longest phrase 28 bytes, ~52 KiB encoded).
// Entries and encoded bytes are both enforced, and neither truncates: a set that does not
// fit is refused, never shortened. 524288 is 512 KiB.
inline constexpr std::size_t max_quickphrase_entries = 8192;
inline constexpr std::size_t max_quickphrase_payload = 524288;
inline constexpr std::size_t quickphrase_revision_length = 65;
// The wide frame bound beside the message IDs is the payload bound plus the response
// envelope. Keep the two in step: a literal that drifts would silently reject a set the
// serializer accepts, or admit a frame the payload bound refuses.
static_assert(max_quick_phrase_frame_payload ==
                  max_quickphrase_payload + response_envelope_size,
              "the QuickPhrase frame bound must be max_quickphrase_payload plus the response envelope");
inline constexpr std::uint32_t settings_api_min_version = 1;
inline constexpr std::size_t max_settings_payload = 60 * 1024;
inline constexpr std::size_t max_settings_nodes = 4096;
inline constexpr std::size_t max_settings_map_entries = 512;
inline constexpr std::size_t max_settings_types = 64;
inline constexpr std::size_t max_settings_options = 512;
inline constexpr std::size_t max_settings_depth = 16;

struct SettingsHello {
  std::uint32_t protocol = 0;
  std::uint32_t api = 0;
};

struct SettingsReplyPrefix {
  SettingsStatus status = SettingsStatus::Error;
  std::string error;
};

namespace settings_detail {

inline bool write_string(std::vector<std::uint8_t> &out, const std::string &value) {
  if (value.size() > max_string_length) {
    return false;
  }
  detail::write_string(out, value);
  return true;
}

inline bool write_value(std::vector<std::uint8_t> &out, const SettingsValue &value,
                        std::size_t depth, std::size_t &nodes) {
  if (depth > max_settings_depth || ++nodes > max_settings_nodes) {
    return false;
  }
  detail::write_u8(out, value.is_map ? 1 : 0);
  if (!value.is_map) {
    return write_string(out, value.scalar);
  }
  if (value.entries.size() > max_settings_map_entries) {
    return false;
  }
  detail::write_u32(out, static_cast<std::uint32_t>(value.entries.size()));
  for (const auto &[key, child] : value.entries) {
    if (!write_string(out, key) || !write_value(out, child, depth + 1, nodes)) {
      return false;
    }
  }
  return true;
}

inline std::optional<SettingsValue> read_value(detail::Reader &reader, std::size_t depth,
                                                std::size_t &nodes) {
  if (depth > max_settings_depth || ++nodes > max_settings_nodes) {
    return std::nullopt;
  }
  const auto tag = reader.read_u8();
  if (!tag || *tag > 1) {
    return std::nullopt;
  }
  if (*tag == 0) {
    auto scalar = reader.read_string();
    if (!scalar) {
      return std::nullopt;
    }
    return SettingsValue::string(std::move(*scalar));
  }
  auto count = reader.read_u32();
  if (!count || *count > max_settings_map_entries || nodes + *count > max_settings_nodes) {
    return std::nullopt;
  }
  SettingsValue value = SettingsValue::object();
  for (std::uint32_t i = 0; i < *count; ++i) {
    auto key = reader.read_string();
    auto child = read_value(reader, depth + 1, nodes);
    if (!key || !child || !value.entries.emplace(std::move(*key), std::move(*child)).second) {
      return std::nullopt;
    }
  }
  return value;
}

inline bool write_option(std::vector<std::uint8_t> &out,
                         const SettingsOptionDescription &option, std::size_t &nodes) {
  if (!write_string(out, option.name) || !write_string(out, option.type) ||
      !write_string(out, option.description) ||
      !write_value(out, option.default_value, 0, nodes) ||
      !write_value(out, option.properties, 0, nodes)) {
    return false;
  }
  return true;
}

inline std::optional<SettingsOptionDescription> read_option(detail::Reader &reader,
                                                             std::size_t &nodes) {
  auto name = reader.read_string();
  auto type = reader.read_string();
  auto description = reader.read_string();
  auto default_value = read_value(reader, 0, nodes);
  auto properties = read_value(reader, 0, nodes);
  if (!name || !type || !description || !default_value || !properties || !properties->is_map) {
    return std::nullopt;
  }
  SettingsOptionDescription option;
  option.name = std::move(*name);
  option.type = std::move(*type);
  option.description = std::move(*description);
  option.default_value = std::move(*default_value);
  option.properties = std::move(*properties);
  return option;
}

inline bool write_snapshot(std::vector<std::uint8_t> &out, const SettingsSnapshot &snapshot) {
  if (!snapshot.values.is_map || snapshot.types.size() > max_settings_types) {
    return false;
  }
  std::size_t nodes = 0;
  if (!write_value(out, snapshot.values, 0, nodes)) {
    return false;
  }
  detail::write_u32(out, static_cast<std::uint32_t>(snapshot.types.size()));
  for (const auto &type : snapshot.types) {
    if (!write_string(out, type.name) || type.options.size() > max_settings_options) {
      return false;
    }
    detail::write_u32(out, static_cast<std::uint32_t>(type.options.size()));
    for (const auto &option : type.options) {
      if (!write_option(out, option, nodes)) {
        return false;
      }
    }
  }
  return out.size() <= max_settings_payload;
}

inline bool read_snapshot(detail::Reader &reader, SettingsSnapshot &snapshot) {
  std::size_t nodes = 0;
  auto values = read_value(reader, 0, nodes);
  auto type_count = reader.read_u32();
  if (!values || !values->is_map || !type_count || *type_count > max_settings_types) {
    return false;
  }
  snapshot.values = std::move(*values);
  snapshot.types.clear();
  snapshot.types.reserve(*type_count);
  for (std::uint32_t i = 0; i < *type_count; ++i) {
    auto name = reader.read_string();
    auto option_count = reader.read_u32();
    if (!name || !option_count || *option_count > max_settings_options ||
        nodes + *option_count * 2 > max_settings_nodes) {
      return false;
    }
    SettingsConfigType type;
    type.name = std::move(*name);
    type.options.reserve(*option_count);
    for (std::uint32_t j = 0; j < *option_count; ++j) {
      auto option = read_option(reader, nodes);
      if (!option) {
        return false;
      }
      type.options.push_back(std::move(*option));
    }
    snapshot.types.push_back(std::move(type));
  }
  return true;
}

inline bool write_selection(std::vector<std::uint8_t> &out,
                            const SettingsSelection &selection) {
  if (selection.available.size() > max_vector_length || !write_string(out, selection.selected)) {
    return false;
  }
  detail::write_u32(out, static_cast<std::uint32_t>(selection.available.size()));
  for (const auto &method : selection.available) {
    if (!write_string(out, method)) {
      return false;
    }
  }
  return out.size() <= max_settings_payload;
}

inline bool read_selection(detail::Reader &reader, SettingsSelection &selection) {
  auto selected = reader.read_string();
  auto count = reader.read_u32();
  if (!selected || !count || *count > max_vector_length) {
    return false;
  }
  selection.selected = std::move(*selected);
  selection.available.clear();
  selection.available.reserve(*count);
  for (std::uint32_t i = 0; i < *count; ++i) {
    auto method = reader.read_string();
    if (!method) {
      return false;
    }
    selection.available.push_back(std::move(*method));
  }
  return true;
}

inline bool write_string_list(std::vector<std::uint8_t> &out,
                              const std::vector<std::string> &items) {
  if (items.size() > max_vector_length) {
    return false;
  }
  detail::write_u32(out, static_cast<std::uint32_t>(items.size()));
  for (const auto &item : items) {
    if (!write_string(out, item)) {
      return false;
    }
  }
  return true;
}

inline bool read_string_list(detail::Reader &reader, std::vector<std::string> &items) {
  auto count = reader.read_u32();
  if (!count || *count > max_vector_length) {
    return false;
  }
  items.clear();
  items.reserve(*count);
  for (std::uint32_t i = 0; i < *count; ++i) {
    auto item = reader.read_string();
    if (!item) {
      return false;
    }
    items.push_back(std::move(*item));
  }
  return true;
}

// ImList: active, fallback, ordered enabled list, available list. Every string is
// capped by max_string_length and every list by max_vector_length, so a bound
// peer cannot drive unbounded allocation; readers fail closed on a short buffer
// or trailing bytes.
inline bool write_im_list(std::vector<std::uint8_t> &out, const ImList &list) {
  return write_string(out, list.active) && write_string(out, list.fallback) &&
         write_string_list(out, list.enabled) && write_string_list(out, list.available) &&
         out.size() <= max_settings_payload;
}

inline bool read_im_list(detail::Reader &reader, ImList &list) {
  auto active = reader.read_string();
  auto fallback = reader.read_string();
  if (!active || !fallback) {
    return false;
  }
  list.active = std::move(*active);
  list.fallback = std::move(*fallback);
  return read_string_list(reader, list.enabled) && read_string_list(reader, list.available);
}

// Dictionary list (settings_api_version 3). The size travels as u32: a dictionary this
// engine can load is a pinyin trie of a few tens of megabytes, and the value is display
// information only, so saturation is honest where an overflow error would not be.
inline void write_dictionary_entry(std::vector<std::uint8_t> &out, const DictionaryEntry &entry) {
  detail::write_string(out, entry.name);
  detail::write_string(out, entry.source);
  detail::write_u8(out, entry.enabled ? 1 : 0);
  detail::write_u32(out, static_cast<std::uint32_t>(entry.size > UINT32_MAX ? UINT32_MAX
                                                                           : entry.size));
}

inline bool write_dictionary_list(std::vector<std::uint8_t> &out, const DictionaryList &list) {
  if (list.entries.size() > max_settings_map_entries) {
    return false;
  }
  detail::write_u32(out, static_cast<std::uint32_t>(list.entries.size()));
  for (const auto &entry : list.entries) {
    write_dictionary_entry(out, entry);
  }
  return out.size() <= max_settings_payload;
}

inline bool read_dictionary_entry(detail::Reader &reader, DictionaryEntry &entry) {
  auto name = reader.read_string();
  auto source = reader.read_string();
  auto enabled = reader.read_u8();
  auto size = reader.read_u32();
  if (!name || !source || !enabled || !size || *enabled > 1) {
    return false;
  }
  entry = DictionaryEntry{std::move(*name), std::move(*source), *enabled == 1, *size};
  return true;
}

inline bool read_dictionary_list(detail::Reader &reader, DictionaryList &list) {
  auto count = reader.read_u32();
  if (!count || *count > max_settings_map_entries) {
    return false;
  }
  list.entries.clear();
  list.entries.reserve(*count);
  for (std::uint32_t i = 0; i < *count; ++i) {
    DictionaryEntry entry;
    if (!read_dictionary_entry(reader, entry)) {
      return false;
    }
    list.entries.push_back(std::move(entry));
  }
  return true;
}

} // namespace settings_detail

inline std::vector<std::uint8_t> serialize_settings_hello(std::uint32_t protocol,
                                                           std::uint32_t api) {
  std::vector<std::uint8_t> payload;
  detail::write_u32(payload, protocol);
  detail::write_u32(payload, api);
  return payload;
}

inline std::optional<SettingsHello> deserialize_settings_hello(const std::uint8_t *data,
                                                               std::size_t size) {
  detail::Reader reader{data, size};
  auto protocol = reader.read_u32();
  auto api = reader.read_u32();
  if (!protocol || !api || !reader.at_end()) {
    return std::nullopt;
  }
  return SettingsHello{*protocol, *api};
}

inline std::vector<std::uint8_t> serialize_settings_get_request(const std::string &uri) {
  std::vector<std::uint8_t> payload;
  if (!settings_detail::write_string(payload, uri)) {
    return {};
  }
  return payload;
}

inline std::optional<std::string> deserialize_settings_get_request(const std::uint8_t *data,
                                                                   std::size_t size) {
  detail::Reader reader{data, size};
  auto uri = reader.read_string();
  if (!uri || !reader.at_end()) {
    return std::nullopt;
  }
  return uri;
}

inline bool serialize_settings_set_request(std::vector<std::uint8_t> &payload,
                                           const std::string &uri,
                                           const SettingsValue &values) {
  payload.clear();
  std::size_t nodes = 0;
  if (!values.is_map || !settings_detail::write_string(payload, uri) ||
      !settings_detail::write_value(payload, values, 0, nodes)) {
    payload.clear();
    return false;
  }
  if (payload.size() > max_settings_payload) {
    payload.clear();
    return false;
  }
  return true;
}

inline bool deserialize_settings_set_request(const std::uint8_t *data, std::size_t size,
                                             std::string &uri, SettingsValue &values) {
  if (size > max_settings_payload) {
    return false;
  }
  detail::Reader reader{data, size};
  auto parsed_uri = reader.read_string();
  std::size_t nodes = 0;
  auto parsed_values = settings_detail::read_value(reader, 0, nodes);
  if (!parsed_uri || !parsed_values || !parsed_values->is_map || !reader.at_end()) {
    return false;
  }
  uri = std::move(*parsed_uri);
  values = std::move(*parsed_values);
  return true;
}

// Stage A: the input-method list-set request carries the desired ordered enabled
// list (Items/0..N). The active method is enabled.front(); the fallback and each
// entry's keyboard layout are preserved server-side, so they are not sent here.
inline std::vector<std::uint8_t> serialize_settings_set_im_list_request(
    const std::vector<std::string> &enabled) {
  std::vector<std::uint8_t> payload;
  if (!settings_detail::write_string_list(payload, enabled) ||
      payload.size() > max_settings_payload) {
    payload.clear();
  }
  return payload;
}

inline bool deserialize_settings_set_im_list_request(const std::uint8_t *data, std::size_t size,
                                                     std::vector<std::string> &enabled) {
  if (size > max_settings_payload) {
    return false;
  }
  detail::Reader reader{data, size};
  if (!settings_detail::read_string_list(reader, enabled) || !reader.at_end()) {
    return false;
  }
  return true;
}

// A dictionary import carries the local file path, never its contents: the Host reads the
// file itself. The next two bytes are the overwrite and enabled-after-import booleans.
// Overwriting preserves the existing enabled state.
inline bool deserialize_settings_import_dictionary_request(const std::uint8_t *data,
                                                           std::size_t size, std::string &path,
                                                           bool &overwrite, bool &enabled_after_import) {
  if (size > max_settings_payload) {
    return false;
  }
  detail::Reader reader{data, size};
  auto read_path = reader.read_string();
  auto flag = reader.read_u8();
  auto enabled = reader.read_u8();
  if (!read_path || !flag || *flag > 1 || !enabled || *enabled > 1 || !reader.at_end()) {
    return false;
  }
  path = std::move(*read_path);
  overwrite = *flag == 1;
  enabled_after_import = *enabled == 1;
  return true;
}

inline bool deserialize_settings_set_dictionary_enabled_request(const std::uint8_t *data,
                                                               std::size_t size,
                                                               std::string &name,
                                                               bool &enabled) {
  if (size > max_settings_payload) {
    return false;
  }
  detail::Reader reader{data, size};
  auto read_name = reader.read_string();
  auto flag = reader.read_u8();
  if (!read_name || !flag || *flag > 1 || !reader.at_end()) {
    return false;
  }
  name = std::move(*read_name);
  enabled = *flag == 1;
  return true;
}

inline bool deserialize_settings_dictionary_name_request(const std::uint8_t *data,
                                                         std::size_t size, std::string &name) {
  if (size > max_settings_payload) {
    return false;
  }
  detail::Reader reader{data, size};
  auto read_name = reader.read_string();
  if (!read_name || !reader.at_end()) {
    return false;
  }
  name = std::move(*read_name);
  return true;
}

namespace settings_detail {

inline bool write_custom_phrase_rows(std::vector<std::uint8_t> &out,
                                     const std::vector<CustomPhraseRow> &rows) {
  if (rows.size() > max_custom_phrase_rows) {
    return false;
  }
  detail::write_u32(out, static_cast<std::uint32_t>(rows.size()));
  for (const auto &row : rows) {
    if (!write_string(out, row.key) || !write_string(out, row.value)) {
      return false;
    }
    detail::write_u32(out, row.order);
    detail::write_u8(out, row.enabled ? 1 : 0);
    if (out.size() > max_settings_payload) {
      return false;
    }
  }
  return out.size() <= max_settings_payload;
}

inline bool read_custom_phrase_rows(detail::Reader &reader, std::vector<CustomPhraseRow> &rows) {
  const auto count = reader.read_u32();
  if (!count || *count > max_custom_phrase_rows) {
    return false;
  }
  rows.clear();
  rows.reserve(*count);
  for (std::uint32_t index = 0; index < *count; ++index) {
    auto key = reader.read_string();
    auto value = reader.read_string();
    const auto order = reader.read_u32();
    const auto enabled = reader.read_u8();
    if (!key || !value || !order || !enabled || *enabled > 1) {
      return false;
    }
    rows.push_back({std::move(*key), *order, std::move(*value), *enabled == 1});
  }
  return reader.at_end();
}

} // namespace settings_detail

inline bool write_custom_phrase_snapshot(std::vector<std::uint8_t> &out,
                                         const CustomPhraseSnapshot &snapshot) {
  if (snapshot.revision.size() != custom_phrase_revision_length ||
      !settings_detail::write_string(out, snapshot.revision)) {
    return false;
  }
  detail::write_u8(out, snapshot.noncanonical ? 1 : 0);
  return settings_detail::write_custom_phrase_rows(out, snapshot.rows);
}

struct SaveCustomPhrases {
  std::string revision;
  std::vector<CustomPhraseRow> rows;
};

inline std::optional<SaveCustomPhrases> deserialize_custom_phrase_save(const std::uint8_t *data,
                                                                      std::size_t size) {
  if (size > max_settings_payload) {
    return std::nullopt;
  }
  detail::Reader reader{data, size};
  auto revision = reader.read_string();
  SaveCustomPhrases request;
  if (!revision || revision->size() != custom_phrase_revision_length ||
      !settings_detail::read_custom_phrase_rows(reader, request.rows)) {
    return std::nullopt;
  }
  request.revision = std::move(*revision);
  return request;
}

namespace settings_detail {

// One QuickPhrase record. Both strings are bounded by max_string_length; the phrase may be
// empty because the upstream loader keeps `key ""` as a record.
inline bool write_quick_phrase_entries(std::vector<std::uint8_t> &out,
                                       const std::vector<QuickPhraseEntry> &entries) {
  if (entries.size() > max_quickphrase_entries) {
    return false;
  }
  detail::write_u32(out, static_cast<std::uint32_t>(entries.size()));
  for (const auto &entry : entries) {
    if (!write_string(out, entry.keyword) || !write_string(out, entry.phrase) ||
        out.size() > max_quickphrase_payload) {
      return false;
    }
  }
  return out.size() <= max_quickphrase_payload;
}

inline bool read_quick_phrase_entries(detail::Reader &reader,
                                      std::vector<QuickPhraseEntry> &entries) {
  const auto count = reader.read_u32();
  if (!count || *count > max_quickphrase_entries) {
    return false;
  }
  entries.clear();
  entries.reserve(*count);
  for (std::uint32_t index = 0; index < *count; ++index) {
    auto keyword = reader.read_string();
    auto phrase = reader.read_string();
    if (!keyword || !phrase) {
      return false;
    }
    entries.push_back({std::move(*keyword), std::move(*phrase)});
  }
  return true;
}

// Flags: user copy, installed copy, enabled, toggleable. Bits outside these four are a
// payload from a build this one does not implement and are refused.
inline constexpr std::uint8_t quick_phrase_flags = 0x0F;

inline bool write_quick_phrase_set(std::vector<std::uint8_t> &out, const QuickPhraseSet &set) {
  std::uint8_t flags = 0;
  if (set.user_copy) {
    flags |= 0x01;
  }
  if (set.installed) {
    flags |= 0x02;
  }
  if (set.enabled) {
    flags |= 0x04;
  }
  if (set.toggleable) {
    flags |= 0x08;
  }
  if (!write_string(out, set.name)) {
    return false;
  }
  detail::write_u8(out, flags);
  detail::write_u32(out, set.entries);
  return true;
}

inline bool read_quick_phrase_set(detail::Reader &reader, QuickPhraseSet &set) {
  auto name = reader.read_string();
  auto flags = reader.read_u8();
  auto entries = reader.read_u32();
  if (!name || !flags || (*flags & ~quick_phrase_flags) != 0 || !entries) {
    return false;
  }
  set = QuickPhraseSet{std::move(*name), (*flags & 0x01) != 0, (*flags & 0x02) != 0,
                       (*flags & 0x04) != 0, (*flags & 0x08) != 0, *entries};
  return true;
}

} // namespace settings_detail

inline bool write_quick_phrase_set_list(std::vector<std::uint8_t> &out,
                                        const QuickPhraseSetList &list) {
  if (list.sets.size() > max_settings_map_entries) {
    return false;
  }
  detail::write_u32(out, static_cast<std::uint32_t>(list.sets.size()));
  for (const auto &set : list.sets) {
    if (!settings_detail::write_quick_phrase_set(out, set)) {
      return false;
    }
  }
  return out.size() <= max_settings_payload;
}

inline bool read_quick_phrase_set_list(detail::Reader &reader, QuickPhraseSetList &list) {
  auto count = reader.read_u32();
  if (!count || *count > max_settings_map_entries) {
    return false;
  }
  list.sets.clear();
  list.sets.reserve(*count);
  for (std::uint32_t index = 0; index < *count; ++index) {
    QuickPhraseSet set;
    if (!settings_detail::read_quick_phrase_set(reader, set)) {
      return false;
    }
    list.sets.push_back(std::move(set));
  }
  return true;
}

inline bool write_quick_phrase_snapshot(std::vector<std::uint8_t> &out,
                                        const QuickPhraseSnapshot &snapshot) {
  if (snapshot.revision.size() != quickphrase_revision_length ||
      !settings_detail::write_string(out, snapshot.revision)) {
    return false;
  }
  detail::write_u8(out, snapshot.noncanonical ? 1 : 0);
  detail::write_u8(out, snapshot.user_copy ? 1 : 0);
  detail::write_u32(out, snapshot.skipped_lines);
  return settings_detail::write_quick_phrase_entries(out, snapshot.entries);
}

inline bool read_quick_phrase_snapshot(detail::Reader &reader, QuickPhraseSnapshot &snapshot) {
  auto revision = reader.read_string();
  auto noncanonical = reader.read_u8();
  auto user_copy = reader.read_u8();
  auto skipped = reader.read_u32();
  if (!revision || revision->size() != quickphrase_revision_length || !noncanonical ||
      *noncanonical > 1 || !user_copy || *user_copy > 1 || !skipped) {
    return false;
  }
  QuickPhraseSnapshot parsed;
  if (!settings_detail::read_quick_phrase_entries(reader, parsed.entries)) {
    return false;
  }
  parsed.revision = std::move(*revision);
  parsed.noncanonical = *noncanonical == 1;
  parsed.user_copy = *user_copy == 1;
  parsed.skipped_lines = *skipped;
  snapshot = std::move(parsed);
  return true;
}

// The set name is a request field only. The Host resolves it against the set list it
// enumerated, so a name can never be joined into a path.
inline std::vector<std::uint8_t> serialize_settings_quick_phrase_name_request(
    const std::string &name) {
  std::vector<std::uint8_t> payload;
  if (!settings_detail::write_string(payload, name)) {
    payload.clear();
  }
  return payload;
}

inline bool deserialize_settings_quick_phrase_name_request(const std::uint8_t *data,
                                                           std::size_t size, std::string &name) {
  if (size > max_settings_payload) {
    return false;
  }
  detail::Reader reader{data, size};
  auto read_name = reader.read_string();
  if (!read_name || !reader.at_end()) {
    return false;
  }
  name = std::move(*read_name);
  return true;
}

inline std::vector<std::uint8_t> serialize_settings_quick_phrase_enabled_request(
    const std::string &name, bool enabled) {
  std::vector<std::uint8_t> payload;
  if (!settings_detail::write_string(payload, name)) {
    payload.clear();
    return payload;
  }
  detail::write_u8(payload, enabled ? 1 : 0);
  return payload;
}

inline bool deserialize_settings_quick_phrase_enabled_request(const std::uint8_t *data,
                                                              std::size_t size, std::string &name,
                                                              bool &enabled) {
  if (size > max_settings_payload) {
    return false;
  }
  detail::Reader reader{data, size};
  auto read_name = reader.read_string();
  auto flag = reader.read_u8();
  if (!read_name || !flag || *flag > 1 || !reader.at_end()) {
    return false;
  }
  name = std::move(*read_name);
  enabled = *flag == 1;
  return true;
}

struct SaveQuickPhraseSet {
  std::string name;
  std::string revision;
  std::vector<QuickPhraseEntry> entries;
};

inline std::optional<SaveQuickPhraseSet> deserialize_quick_phrase_save(const std::uint8_t *data,
                                                                       std::size_t size) {
  if (size > max_quickphrase_payload) {
    return std::nullopt;
  }
  detail::Reader reader{data, size};
  auto name = reader.read_string();
  auto revision = reader.read_string();
  SaveQuickPhraseSet request;
  if (!name || !revision || revision->size() != quickphrase_revision_length ||
      !settings_detail::read_quick_phrase_entries(reader, request.entries) || !reader.at_end()) {
    return std::nullopt;
  }
  request.name = std::move(*name);
  request.revision = std::move(*revision);
  return request;
}

inline std::vector<std::uint8_t> serialize_settings_status(SettingsStatus status,
                                                           const std::string &error) {
  std::vector<std::uint8_t> payload;
  detail::write_u8(payload, static_cast<std::uint8_t>(status));
  (void)settings_detail::write_string(payload, error);
  return payload;
}

inline std::optional<SettingsReplyPrefix>
deserialize_settings_status(detail::Reader &reader, bool allow_conflict = false) {
  auto status = reader.read_u8();
  auto error = reader.read_string();
  const auto last = allow_conflict ? SettingsStatus::Conflict : SettingsStatus::Exists;
  if (!status || *status > static_cast<std::uint8_t>(last) || !error) {
    return std::nullopt;
  }
  return SettingsReplyPrefix{static_cast<SettingsStatus>(*status), std::move(*error)};
}

} // namespace fusion::ipc
