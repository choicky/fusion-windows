#include "fusion/backend.hpp"
#include "fusion/settings_protocol.hpp"
#include "candidate_projection.hpp"
#include "presentation_config.hpp"
#include "file_ops.hpp"
#include "custom_phrase_settings.hpp"
#include "quickphrase_settings.hpp"
#include <fcitx-config/configuration.h>
#include <fcitx-config/iniparser.h>
#include <fcitx-config/rawconfig.h>
#include "startup_group.hpp"
#include "im_list.hpp"
#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <unordered_set>
#include <fcitx-utils/environ.h>
#include <fcitx-utils/eventdispatcher.h>
#include <fcitx-utils/key.h>
#include <fcitx-utils/standardpaths.h>
#include <fcitx-utils/utf8.h>
#include <Fcitx5/Pinyin/pinyin_public.h>
#include <Fcitx5/Punctuation/punctuation_public.h>
#include <fcitx/addoninstance.h>
#include <fcitx/addonloader.h>
#include <fcitx/addonmanager.h>
#include <fcitx/candidatelist.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputmethodengine.h>
#include <fcitx/inputmethodgroup.h>
#include <fcitx/inputmethodmanager.h>
#include <fcitx/inputpanel.h>
#include <fcitx/globalconfig.h>
#include <fcitx/instance.h>
#include <libime/pinyin/pinyindictionary.h>
#include <future>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <windows.h>
#include "learned_snapshot.hpp"
// R51: this header brings <windows.h> with it, so it belongs below the Fcitx and LibIME headers
// and not with the repo's own includes above: PinyinFinal has a member named `IN`, which the
// Windows headers define as a macro, and including Windows first breaks that enum
// (measured: pinyinencoder.h(142) error C2143).
#include "busy_holder.hpp"
#include "application_visits.hpp"
#include "temporary_switch.hpp"
#include "traditional.hpp"

namespace fcitx {
extern FCITXUTILS_EXPORT HINSTANCE mainInstanceHandle;
}
namespace fusion {
namespace {
FCITX_DEFINE_STATIC_ADDON_REGISTRY(registry);
FCITX_IMPORT_ADDON_FACTORY(registry, pinyin);
FCITX_IMPORT_ADDON_FACTORY(registry, chttrans);
FCITX_IMPORT_ADDON_FACTORY(registry, punctuation);
FCITX_IMPORT_ADDON_FACTORY(registry, pinyinhelper);
FCITX_IMPORT_ADDON_FACTORY(registry, quickphrase);
FCITX_IMPORT_ADDON_FACTORY(registry, spell);
FCITX_IMPORT_ADDON_FACTORY(registry, clipboard);
std::atomic<std::uint64_t> next_session{1};
std::once_flag paths_initialized;
constexpr std::size_t operation_bound = frontend_operation_bound;
constexpr std::size_t payload_bound = 4096;
constexpr std::size_t context_bound = 64;
// Transport bounds for one candidate page, not a semantic page size: the visible
// page width belongs to the engine (pinyin configures 7, constrained 3-10).
// D072 keeps numerical thresholds OPEN, so these are engineering constants and
// exceeding them is recorded by CandidatePage::truncated rather than hidden.
// One engine page is at most ten candidates, and a scroll window holds up to five rows of
// them, so the transport bound is the window's, not a page's. It stays a bound: a list with
// a wider page or a longer window is truncated (and reported as such) rather than sized to
// whatever the engine happens to produce.
constexpr std::size_t candidate_page_entries = 64;
constexpr std::size_t candidate_page_bytes = 16384;
// Segment bound for one displayed preedit (after Text::normalize()); an
// engineering transport bound like the others, not a semantic limit.
constexpr std::size_t preedit_segment_bound = 16;
// Engineering bounds for this PoC only; D072 numerical policy remains OPEN.
constexpr auto request_wait = std::chrono::seconds(2);
// Reserve half the request deadline for dispatch, marker handling and reload.
constexpr auto dictionary_retry_budget = request_wait / 2;
static_assert(dictionary_retry_budget < request_wait);
constexpr char input_method_config_prefix[] = "fcitx://config/inputmethod/";
// The official Fcitx global-configuration URI (fcitx5 modules/dbus/dbusmodule.cpp
// globalConfigPath). It is served here with the same GetConfig/SetConfig messages
// and the same dumpDescription/save/load+safeSave+reloadConfig semantics as the
// D-Bus controller uses; no Fusion-specific schema is introduced.
constexpr char global_config_uri[] = "fcitx://config/global";
// The Windows candidate-presentation configuration. Owner authorization 2026-10-22: a
// Windows-specific presentation setting may have its own configuration, while official
// input semantics must not acquire duplicate stores. It is served with the same
// GetConfig/SetConfig messages and the same dumpDescription/safeSave/reload semantics as
// the three official URIs, and it is a normal Fcitx configuration stored in Fcitx's own
// per-user directory — not an additional configuration system. It holds presentation
// only: no Pinyin/Shuangpin value and no global value is repeated here.
constexpr char candidate_presentation_uri[] = "fcitx://config/candidate-presentation";
// The official D-Bus controller's sub-configuration URI for the punctuation addon's zh_CN
// profile (dbusmodule.cpp's fcitx://config/addon/<addon>/<subpath> form). The addon remains
// the only owner of the map: this Host serves the same getSubConfig/setSubConfig/dumpDescription
// path the controller serves, using the existing GetConfig/SetConfig transport.
constexpr char punctuation_options_uri[] = "fcitx://config/addon/punctuation";
constexpr char punctuation_config_uri[] =
    "fcitx://config/addon/punctuation/punctuationmap/zh_CN";
constexpr char punctuation_sub_path[] = "punctuationmap/zh_CN";

bool parse_supported_input_method_uri(const std::string &uri, std::string &name) {
  const std::string prefix = input_method_config_prefix;
  if (!uri.starts_with(prefix)) {
    return false;
  }
  name = uri.substr(prefix.size());
  return name == "pinyin" || name == "shuangpin";
}

bool is_global_config_uri(const std::string &uri) { return uri == global_config_uri; }

bool is_candidate_presentation_uri(const std::string &uri) {
  return uri == candidate_presentation_uri;
}

bool is_punctuation_config_uri(const std::string &uri) {
  return uri == punctuation_config_uri;
}

// The stored preference and the transport enum are two vocabularies for one decision: the
// configuration persists Horizontal/Vertical/AutoScroll, while CandidatePage::layout
// mirrors fcitx::CandidateLayoutHint. Converting in one place keeps the stored value from
// ever becoming a second layout model.
//
// AutoScroll is a row-per-page *arrangement* whose rows are horizontal, so it maps to
// Horizontal here and is carried separately as a presentation flag (see
// candidate_projection_options_for). The page's layout field therefore keeps meaning
// exactly what the engine's hint vocabulary means.
CandidateLayout candidate_layout_for(CandidateLayoutPreference preference) {
  if (preference == CandidateLayoutPreference::Horizontal ||
      preference == CandidateLayoutPreference::AutoScroll)
    return CandidateLayout::Horizontal;
  return CandidateLayout::Vertical;
}

// The tallest window the automatic scrolling arrangement may show, in engine pages (one
// page = one row). The owner's confirmed maximum; the renderer shows fewer when the work
// area cannot hold them.
constexpr int max_scroll_rows = 5;

// A test's own starting preference, named the way the configuration stores it. Empty (the
// product path) keeps the stored value.
CandidateLayoutPreference
fixture_preference(const std::string &name, CandidateLayoutPreference stored) {
  if (name == "Horizontal")
    return CandidateLayoutPreference::Horizontal;
  if (name == "Vertical")
    return CandidateLayoutPreference::Vertical;
  if (name == "AutoScroll")
    return CandidateLayoutPreference::AutoScroll;
  return stored;
}

CandidateProjectionOptions
candidate_projection_options_for(CandidateLayoutPreference preference, std::int32_t window_rows) {
  CandidateProjectionOptions options;
  options.layout = candidate_layout_for(preference);
  options.auto_scroll = preference == CandidateLayoutPreference::AutoScroll;
  // The presentation's capacity when it named one, the maximum otherwise. It is a capacity
  // of *complete* rows, so a scroll page never contains a row the popup cannot draw.
  options.max_scroll_rows = window_rows > 0 ? (std::min)(static_cast<int>(window_rows),
                                                         max_scroll_rows)
                                            : max_scroll_rows;
  return options;
}

// The font the popup draws with, taken from the same stored configuration. Kept as one
// immutable value published whole, so a page can never carry a family from one edit and a
// size from another.
std::shared_ptr<const CandidateFont> candidate_font_for(const CandidatePresentationConfig &config) {
  auto font = std::make_shared<CandidateFont>();
  font->family = config.font_family.value();
  font->size_pt = config.font_size.value();
  return font;
}

// Convert the public RawConfig tree to the same string/map shape used by Fcitx's
// Controller1.GetConfig. An empty map key carries a node's own scalar value.
SettingsValue raw_config_to_settings_value(const fcitx::RawConfig &config) {
  if (!config.hasSubItems()) {
    return SettingsValue::string(config.value());
  }
  SettingsValue result = SettingsValue::object();
  if (!config.value().empty()) {
    result.entries.emplace("", SettingsValue::string(config.value()));
  }
  for (const auto &name : config.subItems()) {
    if (auto child = config.get(name)) {
      result.entries.emplace(name, raw_config_to_settings_value(*child));
    }
  }
  return result;
}

bool settings_value_fill_raw_config(const SettingsValue &value, fcitx::RawConfig &config) {
  if (!value.is_map) {
    config.setValue(value.scalar);
    return true;
  }
  for (const auto &[name, childValue] : value.entries) {
    if (name.empty()) {
      if (childValue.is_map) {
        return false;
      }
      config.setValue(childValue.scalar);
      continue;
    }
    auto child = config.get(name, true);
    if (!child || !settings_value_fill_raw_config(childValue, *child)) {
      return false;
    }
  }
  return true;
}

SettingsValue merge_opaque_map(const SettingsValue &current, const SettingsValue &submitted) {
  if (!current.is_map || !submitted.is_map) {
    return submitted;
  }
  SettingsValue merged = current;
  for (const auto &[key, child] : submitted.entries) {
    const auto found = merged.entries.find(key);
    if (found != merged.entries.end() && found->second.is_map && child.is_map) {
      found->second = merge_opaque_map(found->second, child);
    } else {
      merged.entries[key] = child;
    }
  }
  return merged;
}

const SettingsConfigType *find_config_type(const std::vector<SettingsConfigType> &types,
                                           const std::string &name) {
  const auto found = std::find_if(types.begin(), types.end(), [&name](const auto &type) {
    return type.name == name;
  });
  return found == types.end() ? nullptr : &*found;
}

// RawConfig reads an empty list back as an empty scalar, while the client writes it as an
// empty map. Normalize only that one representation at the schema-defined List boundary, so a
// deliberate empty list compares equal to its readback without turning a missing value, a
// malformed scalar, or a non-empty list into something else. This is the same distinction
// SettingsDraft.SameStoredValue makes on the client.
SettingsValue normalize_empty_list_values(const std::vector<SettingsConfigType> &types,
                                          const std::string &typeName,
                                          const SettingsValue &value) {
  if (!value.is_map) {
    return value;
  }
  const auto *type = find_config_type(types, typeName);
  if (!type) {
    return value;
  }
  SettingsValue result = value;
  for (auto &[name, child] : result.entries) {
    const auto option = std::find_if(type->options.begin(), type->options.end(),
                                     [&name](const auto &candidate) {
                                       return candidate.name == name;
                                     });
    if (option == type->options.end()) {
      continue;
    }
    if (option->type.starts_with("List|")) {
      if (child.is_map && child.entries.empty()) {
        child = SettingsValue::string("");
        continue;
      }
      const std::string elementType = option->type.substr(std::string("List|").size());
      if (child.is_map && find_config_type(types, elementType)) {
        for (auto &[index, item] : child.entries) {
          item = normalize_empty_list_values(types, elementType, item);
        }
      }
      continue;
    }
    if (find_config_type(types, option->type)) {
      child = normalize_empty_list_values(types, option->type, child);
    }
  }
  return result;
}

// ConfigWidget serializes only options it knows. Merge at schema-defined paths
// onto the live RawConfig so unexposed/future fields survive. List/Optional nodes
// replace their whole value tree, which is necessary for list deletions and an
// unchecked Optional value; ordinary nested config types merge recursively.
bool merge_schema_values(const std::vector<SettingsConfigType> &types,
                         const std::string &typeName, const SettingsValue &submitted,
                         SettingsValue &merged, std::string &error, std::size_t depth = 0) {
  if (depth > fusion::ipc::max_settings_depth || !submitted.is_map || !merged.is_map) {
    error = "The submitted configuration does not match the Fcitx schema.";
    return false;
  }
  const auto *type = find_config_type(types, typeName);
  if (!type) {
    error = "Fcitx returned a nested configuration type the settings client could not resolve.";
    return false;
  }
  for (const auto &[name, submittedValue] : submitted.entries) {
    const auto option = std::find_if(type->options.begin(), type->options.end(),
                                     [&name](const auto &candidate) {
                                       return candidate.name == name;
                                     });
    if (option == type->options.end() || option->type == "External") {
      error = "The settings client submitted an option not represented by the current Fcitx schema.";
      return false;
    }
    auto currentValue = merged.entries.find(name);
    if (option->type.starts_with("Optional|")) {
      if (!submittedValue.is_map) {
        error = "An optional Fcitx option was submitted as a scalar.";
        return false;
      }
      if (submittedValue.entries.empty()) {
        merged.entries[name] = submittedValue; // the UI disabled this Optional option
        continue;
      }
      const std::string nestedType = option->type.substr(std::string("Optional|").size());
      if (find_config_type(types, nestedType)) {
        if (currentValue == merged.entries.end()) {
          currentValue = merged.entries.emplace(name, SettingsValue::object()).first;
        }
        SettingsValue nestedSubmitted = submittedValue;
        auto submittedChild = nestedSubmitted.entries.find("Value");
        SettingsValue nestedCurrent = SettingsValue::object();
        if (currentValue->second.is_map) {
          const auto currentChild = currentValue->second.entries.find("Value");
          if (currentChild != currentValue->second.entries.end()) {
            nestedCurrent = currentChild->second;
          }
        }
        if (submittedChild == nestedSubmitted.entries.end() || !nestedSubmitted.is_map ||
            !merge_schema_values(types, nestedType, submittedChild->second, nestedCurrent,
                                 error, depth + 1)) {
          return false;
        }
        nestedSubmitted.entries["Value"] = std::move(nestedCurrent);
        merged.entries[name] = std::move(nestedSubmitted);
      } else {
        merged.entries[name] = merge_opaque_map(
            currentValue == merged.entries.end() ? SettingsValue::object() : currentValue->second,
            submittedValue);
      }
      continue;
    }
    if (option->type.starts_with("List|")) {
      if (!submittedValue.is_map || submittedValue.entries.size() > fusion::ipc::max_settings_map_entries) {
        error = "A list-valued Fcitx option has an invalid value.";
        return false;
      }
      const std::string elementType = option->type.substr(std::string("List|").size());
      SettingsValue mergedList = SettingsValue::object();
      const auto &currentList = currentValue != merged.entries.end() && currentValue->second.is_map
                                    ? currentValue->second
                                    : SettingsValue::object();
      for (std::size_t index = 0; index < submittedValue.entries.size(); ++index) {
        const std::string indexKey = std::to_string(index);
        const auto submittedItem = submittedValue.entries.find(indexKey);
        if (submittedItem == submittedValue.entries.end()) {
          error = "A list-valued Fcitx option has a non-contiguous index.";
          return false;
        }
        const auto currentItem = currentList.entries.find(indexKey);
        SettingsValue item = currentItem == currentList.entries.end()
                                 ? (submittedItem->second.is_map ? SettingsValue::object()
                                                                 : submittedItem->second)
                                 : currentItem->second;
        if (find_config_type(types, elementType) && submittedItem->second.is_map) {
          if (!merge_schema_values(types, elementType, submittedItem->second, item, error,
                                   depth + 1)) {
            return false;
          }
        } else if (submittedItem->second.is_map) {
          item = merge_opaque_map(item, submittedItem->second);
        } else {
          item = submittedItem->second;
        }
        mergedList.entries.emplace(indexKey, std::move(item));
      }
      merged.entries[name] = std::move(mergedList); // preserve edits/deletions/order from UI
      continue;
    }
    if (find_config_type(types, option->type)) {
      if (!submittedValue.is_map) {
        error = "A nested Fcitx configuration option had a scalar value.";
        return false;
      }
      if (currentValue == merged.entries.end()) {
        currentValue = merged.entries.emplace(name, SettingsValue::object()).first;
      }
      if (!merge_schema_values(types, option->type, submittedValue, currentValue->second,
                               error, depth + 1)) {
        return false;
      }
      continue;
    }
    if (submittedValue.is_map) {
      error = "A scalar Fcitx option was submitted as a map.";
      return false;
    }
    merged.entries[name] = submittedValue;
  }
  return true;
}

std::vector<SettingsConfigType> dump_settings_description(const fcitx::Configuration &config) {
  fcitx::RawConfig rawDescription;
  config.dumpDescription(rawDescription);
  std::vector<SettingsConfigType> result;
  for (const auto &typeName : rawDescription.subItems()) {
    auto typeConfig = rawDescription.get(typeName);
    if (!typeConfig) {
      continue;
    }
    SettingsConfigType type;
    type.name = typeName;
    for (const auto &optionName : typeConfig->subItems()) {
      auto optionConfig = typeConfig->get(optionName);
      if (!optionConfig) {
        continue;
      }
      auto typeField = optionConfig->get("Type");
      auto descriptionField = optionConfig->get("Description");
      if (!typeField || !descriptionField) {
        continue;
      }
      SettingsOptionDescription option;
      option.name = optionName;
      option.type = typeField->value();
      option.description = descriptionField->value();
      if (auto defaultField = optionConfig->get("DefaultValue")) {
        option.default_value = raw_config_to_settings_value(*defaultField);
      }
      option.properties = SettingsValue::object();
      optionConfig->visitSubItems([&option](const fcitx::RawConfig &value,
                                            const std::string &path) {
        if (path == "Type" || path == "Description" || path == "DefaultValue") {
          return true;
        }
        option.properties.entries.emplace(path, raw_config_to_settings_value(value));
        return true;
      });
      type.options.push_back(std::move(option));
    }
    result.push_back(std::move(type));
  }
  return result;
}

inline bool is_candidate_action(BackendStimulus::Type type) {
  return type == BackendStimulus::Type::SelectCandidate ||
         type == BackendStimulus::Type::SelectCandidateGlobal ||
         type == BackendStimulus::Type::PageNext || type == BackendStimulus::Type::PagePrev ||
         type == BackendStimulus::Type::CursorPrev || type == BackendStimulus::Type::CursorNext;
}
// R52: the sample point an ENGINE_STATE change is reported from. A candidate action is not a key
// event and has no place in the list of causes, so it reports `unknown` rather than borrowing a
// cause it does not have.
inline const char *engine_state_trigger(BackendStimulus::Type type) {
  if (is_candidate_action(type))
    return "unknown";
  return type == BackendStimulus::Type::KeyRelease ? "mod-release" : "key";
}
// Whether a stimulus carries a character, i.e. is something an input method would compose
// from. Everything else — function keys, bare modifiers, navigation and editing keys — is a
// candidate for the engine's own global hotkeys and stays the engine's business even while
// the context is inactive.
inline bool stimulus_carries_character(const BackendStimulus &stimulus) {
  if (stimulus.type == BackendStimulus::Type::Character ||
      stimulus.type == BackendStimulus::Type::Space)
    return true;
  return (stimulus.keysym >= 0x20 && stimulus.keysym < 0x7f) || stimulus.keysym >= 0x01000000u;
}

// R52: where an InputContext leaves the engine-state change it just observed. The backend owns
// the queue, because the change is noticed on the Fcitx loop thread and read by the Host server
// on the connection thread that caused it; the pair is reported once per move, never per key.
struct EngineStateQueue {
  std::mutex mutex;
  std::vector<EngineStateChange> changes;
};
// R52: whose context this is, in the two ids that name it — the id the owning client bound it
// with and that client's process id. Recorded once, at the bind that brought the context into
// use, so a change reported from here is legible in the TIP's own log without the Host server
// having to work out which connection it came from.
struct EngineIdentity {
  std::uint64_t client_context = 0;
  std::uint32_t owner_pid = 0;
};

class InputContext final : public fcitx::InputContextV2 {
public:
  InputContext(fcitx::Instance &instance, Binding value,
               const std::atomic<CandidateLayoutPreference> &layout_preference,
               const std::atomic<std::shared_ptr<const CandidateFont>> &font,
               EngineIdentity identity, EngineStateQueue &engine_states)
      : fcitx::InputContextV2(instance.inputContextManager(), "fusion-stage3b"), binding(value),
        layout_preference_(layout_preference), font_(font), identity_(identity),
        engine_states_(engine_states) {
    instance_ = &instance;
    setCapabilityFlags(fcitx::CapabilityFlags(fcitx::CapabilityFlag::Preedit) |
                       fcitx::CapabilityFlag::CommitStringWithCursor);
    created();
  }
  entry::Client client;
  entry::TemporarySwitch temporary;
  void prepare_switch() {
    lifecycle = true;
    preparing_ = true;
    temporary.enable(*instance_, *this);
    preparing_ = false;
    lifecycle = false;
  }
  bool active() {
    const auto &items = instance_->inputMethodManager().currentGroup().inputMethodList();
    return !items.empty() && instance_->inputMethod(this) != items.front().name();
  }
  bool unfinished() {
    return !inputPanel().empty() || hasPendingEventsStrictOrder();
  }
  void apply_active(bool target) {
    if (target == active())
      return;
    const auto &group = instance_->inputMethodManager().currentGroup();
    if (group.inputMethodList().empty())
      return;
    lifecycle = true;
    instance_->setCurrentInputMethod(this, target ? group.defaultInputMethod()
                                                : group.inputMethodList().front().name(), true);
    inputPanel().setOverlayMessage({});
    lifecycle = false;
  }
  ~InputContext() override { destroy(); }
  const char *frontend() const override { return "fusion-stage3b"; }
  // Fcitx hands "an inactive context forwards keys to the application" to the keyboard
  // input method, and this runtime compiles none. The frontend half of that rule lives
  // here: whenever the context is inactive, including on the first dispatch,
  // a key that carries a character is the application's and must not reach an input method
  // (which would start composing again).
  //
  // "English" is not "Fcitx stops seeing keys". The engine's own global keys —
  // `Hotkey/TriggerKeys`, `ActivateKeys`, the layout hots — are handled before any input
  // method and deliberately do not require an active context; that is exactly how a
  // configured key turns the input method back on. So character-less keys are still
  // dispatched and the engine decides: a bound key consumes them, anything else comes back
  // as Forward with nothing composed. No second matcher, no hard-coded key.

  // Historical activity remains distinct from current admission.
  bool was_active() const { return ever_active_; }
  bool inactive_passthrough(const BackendStimulus &stimulus) {
    if (!instance_)
      return false;
    // Fcitx keeps the on/off state per input context (InputState is an IC property; the
    // AltTriggerKeys binding calls Instance::toggle(ic) for the event's own context, and
    // Instance::inputMethod(ic) at instance.cpp:1794 reads that context's own InputState
    // before falling back to mostRecentInputContext()). An active context resolves to its
    // local selection or DefaultIM; an inactive one resolves to `Items/0` — Fusion's
    // synthetic off slot. So the per-context answer is: this context is inactive iff
    // inputMethod(this) equals the group's Items/0 name.
    //
    // The comparison relies on two invariants this runtime owns:
    //   (a) Items/0 is the marked off slot (`fusion-off` in Layout, see startup_group.hpp),
    //       never the method in use; the group migration always picks the *other* Pinyin
    //       scheme so active and inactive resolve to different names (group_off_slot_method).
    //   (b) IM switching is not reachable in this runtime (WP3 B6): a bound context keeps
    //       the scheme the group's DefaultIM resolves to; the only way to leave it is the
    //       inactive path, which lands on Items/0.
    // A disabled or password context resolves to `keyboard-<layout>` from
    // Instance::inputMethod(ic), which never equals a pinyin/shuangpin Items/0; those
    // cases are answered before this predicate by the Windows hard policy, so the
    // comparison cannot misclassify them.
    const auto &group = instance_->inputMethodManager().currentGroup();
    if (group.inputMethodList().empty())
      return false;
    const auto off_slot = group.inputMethodList()[0].name();
    if (off_slot.empty() || instance_->inputMethod(this) != off_slot)
      return false;
    return stimulus_carries_character(stimulus);
  }
  // Record that the engine has been active here. Called after every dispatch, so the
  // transition is observed rather than predicted. Uses the same per-context query as
  // inactive_passthrough: an active context resolves to a name other than Items/0.
  //
  // R52: the same observation is the engine-state signal the Host has never reported. `trigger`
  // names this sample point — the context entering use, a key, a modifier release, a page action
  // — and nothing else: it is not a claim that this event caused the move. One line is queued
  // only when the pair (active, name) actually differs from what was last seen here.
  std::uint8_t note_engine_state(const char *trigger) {
    if (!instance_)
      return static_cast<std::uint8_t>(InputModeCode::Unknown);
    const auto &group = instance_->inputMethodManager().currentGroup();
    if (group.inputMethodList().empty())
      return static_cast<std::uint8_t>(InputModeCode::Unknown);
    const auto off_slot = group.inputMethodList()[0].name();
    if (off_slot.empty())
      return static_cast<std::uint8_t>(InputModeCode::Unknown);
    const auto im = instance_->inputMethod(this);
    const bool active = !im.empty() && im != off_slot;
    // R76: the indicator's per-call sample is captured before repeat suppression, so an
    // unchanged state still answers the current call while the R52 log/history below keeps
    // its original sampling, suppression and ordering untouched.
    const std::uint8_t mode = classify_input_mode(true, active, im, off_slot);
    if (active)
      ever_active_ = true;
    if (state_observed_ && active == state_active_ && im == state_method_) {
      return mode; // nothing moved since the last sample: report nothing to the log
    }
    state_observed_ = true;
    state_active_ = active;
    state_method_ = std::string(im);
    std::lock_guard lock(engine_states_.mutex);
    engine_states_.changes.push_back(EngineStateChange{
        identity_.client_context, identity_.owner_pid, active, state_method_, trigger});
    return mode;
  }
  bool preparing_ = false;
  void observe_commit(BackendOperation operation) {
    if (pair_rule.resolve(pair_focus_matches) != entry::PairMode::Off) {
      if (auto *addon = instance_->addonManager().addon("punctuation", true)) {
        operation.pass_over = addon->call<fcitx::IPunctuation::passOverMark>(operation.text);
        if (operation.commit_cursor && pair_rule.mode == entry::PairMode::Caret) {
          const auto split = *operation.commit_cursor;
          const auto close =
              addon->call<fcitx::IPunctuation::closingMark>(operation.text.substr(0, split));
          operation.paired_caret = !close.empty() && close == operation.text.substr(split);
        }
      }
    }
    observe(std::move(operation));
  }
  void commitStringImpl(const std::string &text) override {
    if (preparing_)
      invalid = true;
    observe_commit({BackendOperation::Type::CommitText, text, {}});
  }
  void commitStringWithCursorImpl(const std::string &text, std::size_t cursor) override {
    // Pinyin also uses this callback for ordinary punctuation. An end position
    // (or a commit filter that shortened the text) needs no special placement.
    if (text.empty() || cursor >= fcitx::utf8::length(text)) {
      commitStringImpl(text);
      return;
    }
    if (preparing_)
      invalid = true;
    BackendOperation operation{BackendOperation::Type::CommitText, text};
    const auto offset = fcitx::utf8::ncharByteLength(text.begin(), cursor);
    operation.commit_cursor = static_cast<std::uint32_t>(offset);
    const auto mode = pair_rule.resolve(pair_focus_matches);
    if (mode != entry::PairMode::Caret) {
      auto *addon = instance_->addonManager().addon("punctuation", true);
      const auto opening = text.substr(0, offset);
      const auto closing = text.substr(offset);
      const auto original = fcitx::Key::keySymToUnicode(dispatched_key.sym());
      if (addon) {
        const auto &mapping = addon->call<fcitx::IPunctuation::getPunctuation>("zh_CN", original);
        const bool same_key = mapping.first == opening && mapping.second == closing;
        if (same_key || addon->call<fcitx::IPunctuation::closingMark>(opening) == closing) {
          if (mode == entry::PairMode::Off) {
            // Reuse the addon's per-IC, per-key stack and its own reset event.
            // Candidate selection has no original mapping to toggle.
            const auto &single =
                same_key
                    ? addon->call<fcitx::IPunctuation::pushPunctuation>("zh_CN", this, original)
                    : opening;
            commitStringImpl(single.empty() ? opening : single);
            pass_pair_space =
                dispatched_key.sym() == FcitxKey_space || dispatched_key.sym() == FcitxKey_KP_Space;
            return;
          }
          if (cursor == 1 && fcitx::utf8::length(closing) == 1) {
            operation.commit_cursor.reset();
            operation.pair_left = true;
          }
        }
      }
    }
    observe_commit(std::move(operation));
  }
  // The displayed client preedit: engine outputFilter, segments/format flags and
  // the engine byte cursor (project_client_preedit), never a bare toString().
  void updatePreeditImpl() override {
    if (preparing_ && !inputPanel().clientPreedit().empty())
      invalid = true;
    if (lifecycle)
      return; // fenced bind/reset/close: observe() would drop it anyway
    auto projected = project_client_preedit(*instance_, this, payload_bound, preedit_segment_bound);
    if (!projected) {
      invalid = true;
      return;
    }
    BackendOperation operation{BackendOperation::Type::SetPreedit, std::move(projected->text)};
    operation.preedit = std::move(projected->format);
    observe(std::move(operation));
  }
  void forwardKeyImpl(const fcitx::ForwardKeyEvent &event) override {
    BackendOperation operation{BackendOperation::Type::ForwardKey, event.rawKey().toString(), {}};
    operation.original_key = event.rawKey() == dispatched_key && !event.isRelease();
    observe(std::move(operation));
  }
  void deleteSurroundingTextImpl(int, unsigned) override {
    // Unsupported materialization cannot be silently lost or executed by Fcitx.
    invalid = true;
  }
  void observe(BackendOperation operation) {
    if (lifecycle)
      return; // fenced bind/reset/close: no admitted key or document operation
    if (!batch || (!operation.text.empty() && !fcitx::utf8::validate(operation.text)) ||
        operation.text.size() > payload_bound || batch->operations.size() >= operation_bound) {
      invalid = true;
      return;
    }
    batch->operations.push_back(std::move(operation));
  }
  // Pull the engine's current candidate page and panel rows after a dispatch or a
  // candidate action. The snapshot is always emitted — including an explicitly
  // empty one — because Fcitx has no hide signal: an updated panel with nothing
  // to display IS the signal to close the presentation (InputPanel::empty()).
  void observe_candidate_page() {
    if (invalid)
      return;
    CandidatePage page;
    if (auto list = inputPanel().candidateList()) {
      auto projected = project_candidate_page(
          *instance_, this, list,
          candidate_projection_options_for(layout_preference_.load(std::memory_order_relaxed),
                                           window_rows),
          candidate_page_entries, candidate_page_bytes, payload_bound);
      if (!projected) {
        invalid = true;
        return;
      }
      page = std::move(*projected);
    }
    // The panel rows of the same InputPanel update (auxUp / preedit / auxDown):
    // with them the snapshot can tell "no candidates" from "nothing to show".
    if (!project_panel_text(*instance_, this, page, payload_bound)) {
      invalid = true;
      return;
    }
    // The font is presentation, so it travels with the page it is drawn on. A page built
    // without one (Mock, tests) leaves the fields empty and the popup uses its default.
    if (auto font = font_.load())
      page.font = *font;
    BackendOperation operation{BackendOperation::Type::CandidateSnapshot};
    operation.page = std::move(page);
    observe(std::move(operation));
  }
  // Candidate actions are the engine's own operations, executed on the Fcitx
  // thread against the *current* list. Index bounds are re-checked here because a
  // page can be rebuilt by select() (partial selection replaces the list).
  bool apply_candidate_action(const BackendStimulus &stimulus) {
    auto list = inputPanel().candidateList();
    if (!list)
      return false;
    switch (stimulus.type) {
    case BackendStimulus::Type::SelectCandidate:
      if (stimulus.candidate_index < 0 || stimulus.candidate_index >= list->size())
        return false;
      list->candidate(stimulus.candidate_index).select(this);
      return true;
    case BackendStimulus::Type::SelectCandidateGlobal: {
      // A cell of the scroll window that belongs to another engine page. The word is
      // resolved through the list's own bulk view — the same CandidateWord the engine
      // would hand out for that page — and selected through the same select() every other
      // selection uses, so what commits is still decided only by the engine. No paging is
      // performed to reach it, so the engine's page and its "next was used" state are left
      // exactly as the user left them.
      const int global = stimulus.candidate_index;
      if (global < 0)
        return false;
      auto *common = dynamic_cast<fcitx::CommonCandidateList *>(list.get());
      if (common != nullptr) {
        const int page_size = common->pageSize();
        const int total_pages = common->totalPages();
        if (page_size <= 0 || total_pages <= 0 || global / page_size >= total_pages)
          return false;
      }
      // -1 when the list does not publish pages: then the index is only meaningful as a
      // global one, and the bulk lookup below is the only honest reading of it. Treating it
      // as page-local there would select whatever happened to sit at that position.
      const int local = common != nullptr && common->pageSize() > 0
                            ? global - common->currentPage() * common->pageSize()
                            : -1;
      if (local >= 0 && local < list->size()) {
        list->candidate(local).select(this);
        return true;
      }
      auto *bulk = list->toBulk();
      if (bulk == nullptr)
        return false;
      const int total = bulk->totalSize();
      if (total >= 0 && global >= total)
        return false;
      try {
        bulk->candidateFromAll(global).select(this);
      } catch (const std::exception &) {
        return false; // an index the list cannot produce is not a selection
      }
      return true;
    }
    case BackendStimulus::Type::PageNext: {
      auto *pager = list->toPageable();
      if (!pager || !pager->hasNext())
        return false;
      pager->next();
      // Fcitx paging emits no signal of its own; the UI re-read is the contract.
      updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
      return true;
    }
    case BackendStimulus::Type::PagePrev: {
      auto *pager = list->toPageable();
      if (!pager || !pager->hasPrev())
        return false;
      pager->prev();
      updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
      return true;
    }
    case BackendStimulus::Type::CursorPrev:
    case BackendStimulus::Type::CursorNext: {
      // The engine's own candidate cursor, through the official interface: no second
      // highlight is kept here, and selecting still goes through CandidateWord::select.
      // `toCursorMovable()` answers from the list's own declaration of the interface; a list
      // that is a CommonCandidateList but did not register the pointer is still the same
      // official cursor, so the cast is the fallback rather than a second implementation.
      auto *movable = list->toCursorMovable();
      if (movable == nullptr)
        movable = dynamic_cast<fcitx::CommonCandidateList *>(list.get());
      if (movable == nullptr)
        return false;
      const bool forward = stimulus.type == BackendStimulus::Type::CursorNext;
      // `CommonCandidateList::moveCursor` rotates: past the last candidate it lands on the
      // first. The window must not wrap, so the boundary is decided here — from the engine's
      // own numbers, before the call — and a move that would wrap is refused instead. That
      // refusal is also what lets the frontend hand the key back to the engine as ordinary
      // pinyin-string editing.
      auto *common = dynamic_cast<fcitx::CommonCandidateList *>(list.get());
      const int cursor = common != nullptr ? common->globalCursorIndex() : -1;
      if (cursor >= 0) {
        int total = -1;
        if (auto *bulk = common->toBulk())
          total = bulk->totalSize();
        if (forward && total > 0 && cursor >= total - 1)
          return false;
        if (!forward && cursor <= 0)
          return false;
      }
      if (forward)
        movable->nextCandidate();
      else
        movable->prevCandidate();
      updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
      return true;
    }
    default:
      return false;
    }
  }
  entry::PairRule pair_rule;
  bool pair_focus_matches = false;
  bool pass_pair_space = false;
  fcitx::Key dispatched_key;
  Binding binding;
  fcitx::Instance *instance_ = nullptr; // owned by the Host worker thread
  // The Host's one stored presentation preference, read at projection time. It lives in
  // the backend and outlives every context, so a save is visible to the next projection
  // of every context without any per-context copy that could drift.
  const std::atomic<CandidateLayoutPreference> &layout_preference_;
  // The font the same configuration carries, for the popup's drawing. Read once per
  // projected page; the backend publishes a new immutable value on a save.
  const std::atomic<std::shared_ptr<const CandidateFont>> &font_;
  // R52: the two ids this context is named by in an engine-state report (see EngineIdentity).
  const EngineIdentity identity_;
  // R52: the backend's engine-state queue (see EngineStateQueue above).
  EngineStateQueue &engine_states_;
  std::uint64_t last_stimulus = 0;
  BackendBatch *batch = nullptr;
  bool lifecycle = true;
  bool invalid = false;
  // The rows the presentation said it can show with this dispatch (BackendStimulus::
  // window_rows); 0 = it did not say, and the projection uses the maximum.
  std::int32_t window_rows = 0;
  // Set once the engine has been seen active for this context.
  bool ever_active_ = false;
  // R52: the engine-state pair last reported from here, so `note_engine_state` emits on a move
  // rather than on every sample. `state_observed_` keeps the first sample of a new context from
  // being skipped as "unchanged" against a default-constructed inactive pair.
  bool state_observed_ = false;
  bool state_active_ = false;
  std::string state_method_;
};

// Both pinned safeSave writers create a separate temporary file before
// replacing the destination. The two identities must differ even if their
// times coincide. Close the old handle before save: on Windows even sharing
// DELETE can prevent std::filesystem::rename from replacing its target.
class LearnedFile {
public:
  explicit LearnedFile(const std::filesystem::path &path) : path_(path), before_(inspect(false)) {}

  bool replaced() const {
    const auto after = inspect(true);
    return after && (!before_ || before_->dwVolumeSerialNumber != after->dwVolumeSerialNumber ||
                     before_->nFileIndexHigh != after->nFileIndexHigh ||
                     before_->nFileIndexLow != after->nFileIndexLow);
  }

private:
  std::optional<BY_HANDLE_FILE_INFORMATION> inspect(bool verify) const {
    const auto file = CreateFileW(path_.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
      const auto reason = GetLastError();
      if (reason == ERROR_FILE_NOT_FOUND || reason == ERROR_PATH_NOT_FOUND)
        return std::nullopt;
      throw std::runtime_error("Cannot read learned data.");
    }
    BY_HANDLE_FILE_INFORMATION info{};
    // Read magic, version and a payload byte. The archive reader validates
    // the exact pinned formats before publication.
    unsigned char prefix[9]{};
    DWORD count = 0;
    const bool ok = GetFileInformationByHandle(file, &info) &&
                    !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
                    (!verify || (ReadFile(file, prefix, sizeof(prefix), &count, nullptr) &&
                                 count == sizeof(prefix)));
    CloseHandle(file);
    if (!ok)
      throw std::runtime_error("Cannot verify learned data.");
    return info;
  }

  std::filesystem::path path_;
  std::optional<BY_HANDLE_FILE_INFORMATION> before_;
};

class FcitxBackend final : public Backend {
public:
  explicit FcitxBackend(FcitxBackendOptions options)
      : session_(next_session.fetch_add(1)), options_(options) {
    auto ready = startup_.get_future();
    thread_ = std::thread([this] { run(); });
    if (ready.wait_for(std::chrono::seconds(10)) != std::future_status::ready || !ready.get()) {
      shutdown();
      throw std::runtime_error("Fcitx Host initialization failed; inspect runtime resources");
    }
  }
  ~FcitxBackend() override { shutdown(); }
  bool healthy() const override { return healthy_.load(); }
  std::optional<BackendFence> fence_record() const override {
    std::lock_guard lock(fence_mutex_);
    return fence_;
  }
  std::uint64_t session_id() const override { return session_; }
  bool bind(Binding binding) override {
    std::uint8_t ignored_mode = 0;
    return bind_with_mode(binding, ignored_mode);
  }
  bool bind_with_mode(Binding binding, std::uint8_t &mode) override {
    mode = 0;
    // Shared for the same reason as send's output batch: on an invoke timeout the loop lambda
    // may finish later and must never write through a dead stack reference. Only a completed
    // successful bind publishes the sample to the caller.
    auto observed = std::make_shared<std::uint8_t>(0);
    const bool ok = invoke("bind", [this, binding, observed] {
      const bool live = contexts_.contains(binding.context);
      if (live || contexts_.size() >= context_bound) {
        // R51: the owner note is recorded before this call, because a context must never be
        // live without the process that owns it. A bind that is refused must not leave that
        // note behind, so a refusal on capacity forgets it. A context that is already bound
        // keeps the owner it was bound with: that is a second claim on a live context, not a
        // refused one.
        if (!live)
          owners_.erase(binding.context);
        if (options_.on_bind_refused)
          options_.on_bind_refused(live, contexts_.size());
        return false;
      }
      // R52: the ids an engine-state report for this context is named by are the ones the owner
      // note recorded immediately before this bind: the client's own context id and its process.
      const EngineIdentity identity{client_context_of(binding.context), owner_of(binding.context)};
      auto context = std::make_unique<InputContext>(*instance_, binding, candidate_preference_,
                                                    candidate_font_, identity, engine_states_);
      context->client.identify(identity.owner_pid);
      if (options_.fixture_executable)
        context->client.key = entry::identity(options_.fixture_executable(binding.context));
      context->pair_rule = entry::pair_rule(context->client.key);
      context->temporary.observe(*instance_, *context);
      context->focusIn();
      // The profile decides the input method (U1): the bound context starts in the
      // group's current input method (Items/0) as Fcitx resolves it, never in a
      // hard-coded name. DefaultIM is Fcitx's fallback, not the selection.
      const auto &group = instance_->inputMethodManager().currentGroup();
      const auto names = method_names(group);
      const auto method = selection::binding_input_method(
          names.empty() ? std::string() : names.front(), group.defaultInputMethod());
      if (!method.empty() && instance_->globalConfig().activeByDefault())
        instance_->setCurrentInputMethod(context.get(), method, true);
      // Fcitx initializes InputState from the migrated global default. Entry
      // can subsequently override this for the focused application.
      context->prepare_switch();
      if (context->invalid)
        return false;
      *observed = context->note_engine_state("focus");
      context->lifecycle = false;
      contexts_.emplace(binding.context, std::move(context));
      return true;
    });
    if (ok)
      mode = *observed;
    return ok;
  }
  std::optional<EntryState> preview(std::uint32_t pid, EntryFacts facts) override {
    auto result = std::make_shared<EntryState>();
    if (!invoke("visit", [this, pid, facts, result] {
          entry::Client client;
          client.identify(pid);
          const auto &group = instance_->inputMethodManager().currentGroup();
          if (group.inputMethodList().empty())
            return false;
          const auto &off = group.inputMethodList().front().name();
          const bool active = visits_.preview(client, contexts_, instance_->globalConfig(), facts);
          result->active = active;
          result->mode = classify_input_mode(true, active,
              active ? group.defaultInputMethod() : off, off);
          return true;
        }))
      return {};
    return *result;
  }

  std::optional<EntryState> enter(Binding binding, EntryFacts facts) override {
    auto result = std::make_shared<EntryState>();
    if (!invoke("entry", [this, binding, facts, result] {
          auto *context = find(binding);
          if (!context || context->invalid)
            return false;
          visits_.enter(*context, contexts_, instance_->globalConfig(), facts);
          if (!facts.pending)
            context->prepare_switch();
          if (context->invalid)
            return false;
          result->active = context->active();
          result->mode = context->note_engine_state("focus");
          if (context->pair_rule.mode == entry::PairMode::Left)
            result->pair_focus_class.emplace(context->pair_rule.focus_class);
          return true;
        }))
      return {};
    return *result;
  }

  bool reset(Binding binding) override {
    return invoke("reset", [this, binding] {
      auto *context = find(binding);
      if (!context)
        return false;
      context->lifecycle = true;
      context->reset();
      context->invalid = false;
      context->lifecycle = false;
      return true;
    });
  }
  void unbind(Binding binding) override {
    (void)invoke("unbind", [this, binding] {
      auto *context = find(binding);
      if (!context)
        return false;
      context->lifecycle = true;
      contexts_.erase(binding.context);
      owners_.erase(binding.context);
      return true;
    });
  }
  void note_context_owner(std::uint64_t context, std::uint64_t client_context,
                          std::uint32_t client_pid) override {
    (void)invoke("bind", [this, context, client_context, client_pid] {
      owners_[context] = ContextOwner{client_context, client_pid};
      return true;
    });
  }
  // R52: the engine-state changes the contexts recorded, oldest first. Taken without `invoke`:
  // the queue is mutex-guarded precisely so that this read does not have to wait for the Fcitx
  // event loop it was written on, and so a diagnostic drain can never add a loop round trip to
  // the request that triggered it.
  std::vector<EngineStateChange> take_engine_state_changes() override {
    std::lock_guard lock(engine_states_.mutex);
    return std::exchange(engine_states_.changes, {});
  }
  BackendBatch send(const BackendStimulus &stimulus) override {
    BackendBatch result{session_, stimulus.binding, stimulus.stimulus_id};
    auto output = std::make_shared<BackendBatch>(result);
    if (!invoke(is_candidate_action(stimulus.type) ? "candidate" : "key",
                [this, stimulus, output] {
#ifdef FUSION_R69_STALL
          // Only the private fault target stalls inside the real dispatch wait.
          std::this_thread::sleep_for(std::chrono::minutes(1));
#endif
          auto *context = find(stimulus.binding);
          if (!context || context->invalid || stimulus.stimulus_id <= context->last_stimulus)
            return false;
          context->last_stimulus = stimulus.stimulus_id;
          context->batch = output.get();
          context->dispatched_key = fcitx::Key();
          context->pair_focus_matches = stimulus.pair_focus_matches;
          context->pass_pair_space = false;
          // The presentation's own row capacity travels with the key that caused this
          // dispatch, so the window this projection plans is the window the popup can draw.
          context->window_rows = stimulus.window_rows;
          try {
            if (is_candidate_action(stimulus.type)) {
              // A non-key stimulus carries no key identity, so it is never a
              // Forward: either the engine performed the operation, or nothing was
              // admitted and the caller receives a Reject with an empty batch.
              if (!context->apply_candidate_action(stimulus)) {
                context->batch = nullptr;
                return false;
              }
              output->disposition = BackendBatch::Disposition::Consumed;
            } else {
              // A stimulus that carries a keysym is identified by it; the symbolic name is
              // only the fallback for the semantic key classes.
              const auto key =
                  stimulus.keysym
                      ? fcitx::Key(static_cast<fcitx::KeySym>(stimulus.keysym),
                                   fcitx::KeyStates(stimulus.modifiers))
                      : fcitx::Key(key_name(stimulus));
              // Notify watchers only. InputContext::forwardKey would also call the
              // frontend, duplicating text already handled by the application.
              if (stimulus.preceding != ApplicationInput::None) {
                const auto symbol = stimulus.preceding == ApplicationInput::Digit
                                        ? FcitxKey_0 : FcitxKey_Return;
                instance_->postEvent(fcitx::ForwardKeyEvent(context, fcitx::Key(symbol)));
              }
              const bool before = context->active();
              const bool was_active = context->was_active();
              if (!context->inactive_passthrough(stimulus)) {
                context->dispatched_key = key;
                fcitx::KeyEvent event(context, key,
                                      stimulus.type == BackendStimulus::Type::KeyRelease);
                const bool consumed = context->keyEvent(event);
                // Selecting a closing candidate can return an unhandled Space.
                // Its marked commit already consumed that selection gesture.
                const bool selected_close =
                    (key.sym() == FcitxKey_space || key.sym() == FcitxKey_KP_Space) &&
                    std::any_of(output->operations.begin(), output->operations.end(),
                                [](const auto &op) { return !op.pass_over.empty(); });
                output->disposition = (consumed || selected_close) && !context->pass_pair_space
                                          ? BackendBatch::Disposition::Consumed
                                          : BackendBatch::Disposition::Forward;
                output->context_was_active = was_active;
              } else {
                // The engine is inactive for this context, so the key is the
                // application's: nothing was composed, nothing is forwarded twice.
                output->disposition = BackendBatch::Disposition::Forward;
              }
              if (context->temporary.supplied())
                output->admission = context->active();
              if (context->active() != before)
                visits_.publish(*context, contexts_, entry::sharing(instance_->globalConfig()));
              if (context->client.participating && stimulus_carries_character(stimulus) &&
                  stimulus.type != BackendStimulus::Type::KeyRelease)
                visits_.policy.remember(context->client.name, context->client.key);
            }
            context->observe_candidate_page();
            output->mode = context->note_engine_state(engine_state_trigger(stimulus.type));
          } catch (...) {
            context->batch = nullptr;
            context->invalid = true;
            throw;
          }
          context->batch = nullptr;
          return !context->invalid;
        }))
      return result;
    return *output;
  }

  SettingsStatus settings_get_config(const std::string &uri, SettingsSnapshot &snapshot,
                                     std::string &error) override {
    if (uri == ipc::traditional_uri)
      return traditional_config(nullptr, snapshot, error);
    if (ipc::application_request(uri))
      return application_config(uri, nullptr, snapshot, error);
    if (is_global_config_uri(uri)) {
      auto result = std::make_shared<SettingsSnapshot>();
      const auto status =
          invoke_settings([this, result](std::string &taskError) {
                          return read_global_settings_on_loop(*result, taskError);
                        },
                        error, SettingsStatus::Timeout);
      if (status == SettingsStatus::Ok) {
        snapshot = std::move(*result);
      }
      return status;
    }
    if (is_candidate_presentation_uri(uri)) {
      auto result = std::make_shared<SettingsSnapshot>();
      const auto status =
          invoke_settings([this, result](std::string &taskError) {
                          return read_presentation_settings_on_loop(*result, taskError);
                        },
                        error, SettingsStatus::Timeout);
      if (status == SettingsStatus::Ok) {
        snapshot = std::move(*result);
      }
      return status;
    }
    if (uri == punctuation_options_uri || is_punctuation_config_uri(uri)) {
      auto result = std::make_shared<SettingsSnapshot>();
      const auto status =
          invoke_settings([this, result, options = uri == punctuation_options_uri](std::string &taskError) {
                            if (options)
                              return punctuation_options_on_loop(nullptr, *result, taskError);
                            return read_punctuation_settings_on_loop(*result, taskError);
                          },
                          error, SettingsStatus::Timeout);
      if (status == SettingsStatus::Ok) {
        snapshot = std::move(*result);
      }
      return status;
    }
    std::string method;
    if (!parse_supported_input_method_uri(uri, method)) {
      error = "Only the Global, candidate-presentation, punctuation and "
              "Pinyin/Shuangpin input-method settings are available.";
      return SettingsStatus::Invalid;
    }
    auto result = std::make_shared<SettingsSnapshot>();
    const auto status = invoke_settings(
        [this, method, result](std::string &taskError) {
          return read_settings_on_loop(method, *result, taskError);
        },
        error, SettingsStatus::Timeout);
    if (status == SettingsStatus::Ok) {
      snapshot = std::move(*result);
    }
    return status;
  }

  SettingsStatus settings_set_config(const std::string &uri, const SettingsValue &submitted,
                                     SettingsSnapshot &snapshot, std::string &error) override {
    if (uri == ipc::traditional_uri)
      return traditional_config(&submitted, snapshot, error);
    if (ipc::application_request(uri))
      return application_config(uri, &submitted, snapshot, error);
    if (!submitted.is_map) {
      error = "The settings request is invalid.";
      return SettingsStatus::Invalid;
    }
    if (is_global_config_uri(uri)) {
      auto result = std::make_shared<SettingsSnapshot>();
      const auto status =
          invoke_settings([this, submitted, result](std::string &taskError) {
                            return apply_global_settings_on_loop(submitted, *result, taskError);
                          },
                          error, SettingsStatus::Indeterminate);
      if (status == SettingsStatus::Ok) {
        snapshot = std::move(*result);
      }
      return status;
    }
    if (is_candidate_presentation_uri(uri)) {
      auto result = std::make_shared<SettingsSnapshot>();
      const auto status =
          invoke_settings([this, submitted, result](std::string &taskError) {
                            return apply_presentation_settings_on_loop(submitted, *result,
                                                                      taskError);
                          },
                          error, SettingsStatus::Indeterminate);
      if (status == SettingsStatus::Ok) {
        snapshot = std::move(*result);
      }
      return status;
    }
    if (uri == punctuation_options_uri || is_punctuation_config_uri(uri)) {
      auto result = std::make_shared<SettingsSnapshot>();
      const auto status =
          invoke_settings([this, submitted, result, options = uri == punctuation_options_uri](std::string &taskError) {
                            if (options)
                              return punctuation_options_on_loop(&submitted, *result, taskError);
                            return apply_punctuation_settings_on_loop(submitted, *result,
                                                                      taskError);
                          },
                          error, SettingsStatus::Indeterminate);
      if (status == SettingsStatus::Ok) {
        snapshot = std::move(*result);
      }
      return status;
    }
    std::string method;
    if (!parse_supported_input_method_uri(uri, method)) {
      error = "The settings request is invalid.";
      return SettingsStatus::Invalid;
    }
    auto result = std::make_shared<SettingsSnapshot>();
    const auto status = invoke_settings(
        [this, method, submitted, result](std::string &taskError) {
          return apply_settings_on_loop(method, submitted, *result, taskError);
        },
        error, SettingsStatus::Indeterminate);
    if (status == SettingsStatus::Ok) {
      snapshot = std::move(*result);
    }
    return status;
  }

  SettingsStatus settings_get_selection(SettingsSelection &selection,
                                        std::string &error) override {
    auto result = std::make_shared<SettingsSelection>();
    const auto status = invoke_settings(
        [this, result](std::string &taskError) { return selection_on_loop(*result, taskError); },
        error, SettingsStatus::Timeout);
    if (status == SettingsStatus::Ok) {
      selection = std::move(*result);
    }
    return status;
  }

  SettingsStatus settings_select_input_method(const std::string &method,
                                              SettingsSelection &selection,
                                              std::string &error) override {
    if (method != "pinyin" && method != "shuangpin") {
      error = "Only Pinyin and Shuangpin can be selected.";
      return SettingsStatus::Invalid;
    }
    auto result = std::make_shared<SettingsSelection>();
    const auto status = invoke_settings(
        [this, method, result](std::string &taskError) {
          auto &manager = instance_->inputMethodManager();
          if (!manager.entry(method)) {
            taskError = "The requested input method is not available in this Host.";
            return SettingsStatus::Unsupported;
          }
          const auto &liveGroup = manager.currentGroup();
          const std::string liveCurrent = liveGroup.inputMethodList().empty()
                                              ? std::string()
                                              : liveGroup.inputMethodList().front().name();
          if (liveCurrent == method) {
            return selection_on_loop(*result, taskError);
          }
          if (const auto holder = composition_holder_on_loop(); holder.busy) {
            // Same reason as the list below: the switch is `setGroup`, which deactivates the
            // engine of every composing context.
            taskError = busy_holder(holder) +
                        "Switching the input method deactivates the engine of every context "
                        "that is still composing, and the switch is stored by that same "
                        "official call, so it cannot be applied while a buffer is live. "
                        "Nothing was written.";
            return SettingsStatus::Busy;
          }
          auto group = liveGroup;
          auto &items = group.inputMethodList();
          const auto oldCurrent = items.empty() ? std::string() : items.front().name();
          auto target = std::find_if(items.begin(), items.end(), [&method](const auto &item) {
            return item.name() == method;
          });
          if (target == items.end()) {
            items.emplace_back(method);
            target = std::prev(items.end());
          }
          if (target != items.begin()) {
            std::rotate(items.begin(), target, std::next(target));
          }
          // Preserve every existing group entry, its layout, and the old current
          // input method as the fallback. Items/0 remains the selected method.
          const std::string fallback = oldCurrent.empty() || oldCurrent == method
                                           ? (items.size() > 1 ? items[1].name() : method)
                                           : oldCurrent;
          group.setDefaultInputMethod(fallback);
          manager.setGroup(std::move(group));
          manager.save();
          return selection_on_loop(*result, taskError);
        },
        error, SettingsStatus::Indeterminate);
    if (status == SettingsStatus::Ok) {
      selection = std::move(*result);
    }
    return status;
  }

  SettingsStatus settings_get_im_list(ImList &list, std::string &error) override {
    auto result = std::make_shared<ImList>();
    const auto status = invoke_settings(
        [this, result](std::string &taskError) { return im_list_on_loop(*result, taskError); },
        error, SettingsStatus::Timeout);
    if (status == SettingsStatus::Ok) {
      list = std::move(*result);
    }
    return status;
  }

  SettingsStatus settings_set_im_list(const std::vector<std::string> &enabled, ImList &list,
                                      std::string &error) override {
    auto result = std::make_shared<ImList>();
    const auto status = invoke_settings(
        [this, enabled, result](std::string &taskError) {
          return apply_im_list_on_loop(enabled, *result, taskError);
        },
        error, SettingsStatus::Indeterminate);
    if (status == SettingsStatus::Ok) {
      list = std::move(*result);
    }
    return status;
  }

  SettingsStatus settings_search_words(const std::string &query, std::uint32_t offset,
                                       std::uint32_t limit, std::uint64_t revision,
                                       WordPage &page, std::string &error) override {
    auto list = std::make_shared<fcitx::PinyinUserWordList>();
    auto status = invoke_settings([this, list](std::string &) {
      auto *addon = instance_->addonManager().addon("pinyin", true);
      if (!addon) return SettingsStatus::Unsupported;
      *list = addon->call<fcitx::IPinyinEngine::listUserWords>();
      return list->result == fcitx::PinyinUserWordResult::Ok ? SettingsStatus::Ok
                                                             : SettingsStatus::Error;
    }, error, SettingsStatus::Timeout);
    if (status != SettingsStatus::Ok) return status;

    // Filter the owned copy off the engine thread. A page cursor covers the ordered
    // matches, including learning outside Settings. No per-client snapshot is retained.
    std::uint64_t hash = 14695981039346656037ULL;
    auto mix = [&hash](const std::string &s) {
      for (unsigned char c : s) hash = (hash ^ c) * 1099511628211ULL;
      hash = (hash ^ 0xff) * 1099511628211ULL;
    };
    std::string spelling = query;
    for (auto i = spelling.find("ü"); i != std::string::npos; i = spelling.find("ü", i + 1))
      spelling.replace(i, 2, "v");
    // Empty status prefix, total and cursor, then two length-prefixed fields per row.
    std::size_t bytes = 5 + 4 + 8;
    bool full = false;
    for (auto &[reading, word, cost] : list->words) {
      if (!query.empty() && word.find(query) == std::string::npos &&
          reading.find(spelling) == std::string::npos) continue;
      mix(reading);
      mix(word);
      if (page.total++ < offset || full) continue;
      if (word.size() > ipc::max_string_length || reading.size() > ipc::max_string_length)
        return SettingsStatus::Error;
      bytes += 8 + reading.size() + word.size();
      full = bytes > ipc::max_settings_payload || page.rows.size() == limit;
      if (!full) page.rows.emplace_back(std::move(reading), std::move(word));
    }
    page.revision = hash ? hash : 1;
    return offset > page.total || (revision && revision != page.revision)
               ? SettingsStatus::Conflict : SettingsStatus::Ok;
  }

  SettingsStatus settings_edit_word(const WordEdit &edit, std::string &error) override {
    using Result = fcitx::PinyinUserWordResult;
    return invoke_settings([this, edit](std::string &reason) {
      auto *addon = instance_->addonManager().addon("pinyin", true);
      if (!addon) return SettingsStatus::Unsupported;
      Result result;
      switch (edit.action) {
      case WordAction::Add:
        result = addon->call<fcitx::IPinyinEngine::addUserWord>(edit.reading, edit.word);
        break;
      case WordAction::Change:
        result = addon->call<fcitx::IPinyinEngine::changeUserWordReading>(edit.reading, edit.word, edit.replacement);
        break;
      case WordAction::Remove:
        result = addon->call<fcitx::IPinyinEngine::removeUserWord>(edit.reading, edit.word);
        break;
      default: return SettingsStatus::Invalid;
      }
      switch (result) {
      case Result::Ok: return SettingsStatus::Ok;
      case Result::Busy: return SettingsStatus::Busy;
      case Result::AlreadyExists: return SettingsStatus::Exists;
      case Result::NotFound: return SettingsStatus::Conflict;
      case Result::InvalidReading: reason = "reading"; return SettingsStatus::Invalid;
      case Result::InvalidWord: reason = "word"; return SettingsStatus::Invalid;
      case Result::DictionarySaveFailed: reason = "dictionary"; break;
      case Result::HistorySaveFailed: reason = "history"; break;
      case Result::RollbackFailed: reason = "rollback"; break;
      case Result::InternalError: break;
      }
      return SettingsStatus::Error;
    }, error, SettingsStatus::Indeterminate);
  }

  SettingsStatus settings_save_personal_data(std::string &error) override {
    // The dispatcher also carries the pinyin addon's queued English writes. The
    // general save does not retry a failed English write. Back up its disk state.
    return invoke_settings(
        [this](std::string &failure) {
          const auto root = fcitx::StandardPaths::global().userDirectory(
              fcitx::StandardPathsType::PkgData);
          if (root.empty() || !instance_->addonManager().addon("pinyin", true)) {
            failure = "Personal data storage is unavailable.";
            return SettingsStatus::Error;
          }
          try {
            const auto target = learned_snapshot::prepare();
            const auto dir = root / "pinyin";
            if (learned_snapshot::exists_unlinked(root, true))
              learned_snapshot::exists_unlinked(dir, true);
            const LearnedFile dictionary(dir / learned_snapshot::dictionary);
            const LearnedFile history(dir / learned_snapshot::history);
            instance_->save();
            if (dictionary.replaced() && history.replaced()) {
              learned_snapshot::copy_files(dir, target);
              return SettingsStatus::Ok;
            }
          } catch (...) {
            // Filesystem exceptions may carry profile paths. Never forward them.
          }
          failure = "Could not confirm personal data backup.";
          return SettingsStatus::Error;
        },
        error, SettingsStatus::Indeterminate);
  }

  // Pinyin dictionary management. The engine loads `pinyin/dictionaries/*.dict` from the
  // data roots it already searches (the per-user one first), skips a name whose
  // `<stem>.disable` exists beside it, and re-reads the whole set in `loadExtraDict()` —
  // which the addon runs when its `dictmanager` sub-config is set. This layer therefore
  // owns file placement and conversion only; it keeps no list, because `locate()` is the
  // list and the `.disable` marker is the enabled state.
  SettingsStatus settings_list_dictionaries(DictionaryList &list, std::string &error) override {
    return dictionaries_list(list, error);
  }

  SettingsStatus settings_import_dictionary(const std::string &path, bool overwrite,
                                             bool enabled_after_import,
                                            DictionaryEntry &imported, DictionaryList &list,
                                            std::string &error) override {
    namespace fs = std::filesystem;
    const fs::path source = path_from_utf8(path);
    std::error_code ec;
    if (source.empty() || !fs::is_regular_file(source, ec)) {
      error = "The selected file cannot be read.";
      return SettingsStatus::Invalid;
    }

    auto extension = source.extension().wstring();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    const bool binary = extension == L".dict";
    if (!binary && extension != L".txt") {
      if (extension == L".scel") {
        error = "Open the .scel file in Fusion Settings to convert it before import.";
        return SettingsStatus::Unsupported;
      }
      error = "Only Fcitx/LibIME .dict files and text dictionaries (.txt) can be imported.";
      return SettingsStatus::Invalid;
    }

    const std::string name = wide_to_utf8(source.stem().wstring());
    if (name.empty() || name.size() > 128 || name.find_first_of("\\/:*?\"<>|") != std::string::npos) {
      error = "The file name cannot be used as a dictionary name.";
      return SettingsStatus::Invalid;
    }

    const fs::path directory = dictionary_directory(true);
    const fs::path target = dictionary_file(directory, name, ".dict");
    if (target.empty()) {
      error = "The file name cannot be used as a dictionary name.";
      return SettingsStatus::Invalid;
    }
    if (fs::exists(target, ec) && !overwrite) {
      error = "A dictionary named \"" + name + "\" already exists. Confirm whether to replace it.";
      return SettingsStatus::Exists;
    }

    if (!fs::create_directories(directory, ec) && !fs::is_directory(directory, ec)) {
      error = "The dictionary directory could not be created.";
      return SettingsStatus::Error;
    }

    // Reading and converting is the slow part, so it happens here, off the engine's loop: a
    // large text dictionary takes seconds, and blocking the loop for that would stall every
    // context. Nothing in the engine's dictionary set changes until the callback below.
    auto staging = std::make_shared<StagingFile>();
    if (!staging->create(directory, error)) {
      return SettingsStatus::Error;
    }

    {
      libime::PinyinDictionary probe;
      std::ifstream in(source, std::ios::binary);
      if (!in) {
        error = "The selected file could not be opened.";
        return SettingsStatus::Invalid;
      }
      try {
        // Loading it is the only honest validation: a .dict is a trie dump, and a truncated
        // or foreign file fails here rather than inside the engine later.
        probe.load(0, in, binary ? libime::PinyinDictFormat::Binary
                                 : libime::PinyinDictFormat::Text);
      } catch (const std::exception &e) {
        // The existing dictionary is untouched: nothing has been renamed over it.
        error = binary ? std::string("This file is not a loadable pinyin dictionary: ") + e.what()
                       : std::string("No dictionary entry could be read from this text file: ") +
                             e.what();
        return SettingsStatus::Invalid;
      }
      if (in.bad()) {
        error = "The dictionary file could not be read to the end.";
        return SettingsStatus::Error;
      }
      in.close();

      // libime skips a line it cannot parse and reports nothing, so a file with no valid line
      // parses "successfully" into an empty trie. Writing that over an installed dictionary
      // would delete the user's words, so the parse result itself is what is checked — not
      // that the parse returned. A file with some invalid lines and at least one valid entry
      // is still accepted, which is libime's own tolerance and not a format policy here.
      const auto *trie = probe.trie(0);
      if (!trie || trie->empty()) {
        error = binary ? std::string("This file is not a loadable pinyin dictionary: it holds "
                                     "no entry.")
                       : std::string("No dictionary entry could be read from this text file.");
        return SettingsStatus::Invalid;
      }

      if (binary) {
        fs::copy_file(source, staging->path(), fs::copy_options::overwrite_existing, ec);
        if (ec) {
          error = "The dictionary file could not be copied: " + ec.message();
          return SettingsStatus::Error;
        }
      } else {
        std::ofstream out(staging->path(), std::ios::binary | std::ios::trunc);
        if (!out) {
          error = "The converted dictionary could not be written.";
          return SettingsStatus::Error;
        }
        probe.save(0, out, libime::PinyinDictFormat::Binary);
        out.close();
        if (!out) {
          error = "The converted dictionary could not be written.";
          return SettingsStatus::Error;
        }
      }
    }

    // One callback for the part that must not be interrupted: the composition check, the
    // replacement of the installed file, and the engine's reload. A key that starts a
    // composition cannot land between them, and a live composition stops the replacement
    // instead of having the candidate source swapped underneath it.
    const fs::path marker = dictionary_file(directory, name, ".dict.disable");
    const auto applied = dictionaries_apply_on_loop(
        [staging, target, marker, overwrite, enabled_after_import](std::string &taskError) {
          std::error_code queryError;
          const bool replacing = fs::exists(target, queryError);
          if (queryError) {
            taskError = "The installed dictionary could not be checked: " + queryError.message();
            return SettingsStatus::Error;
          }
          if (replacing && !overwrite) {
            taskError = "A dictionary with that name already exists. Confirm whether to replace it.";
            return SettingsStatus::Exists;
          }
          // An overwrite leaves the engine's existing marker alone.
          bool markerCreated = false;
          if (!replacing && !enabled_after_import &&
              !ensure_dictionary_marker(marker, markerCreated, taskError)) {
            return SettingsStatus::Error;
          }
          const auto replacement = replace_dictionary_file(
              staging->path(), target, replacing, dictionary_retry_budget, taskError);
          if (replacement != SettingsStatus::Ok) {
            std::error_code rollbackError;
            if (markerCreated) {
              fs::remove(marker, rollbackError);
            }
            if (rollbackError) {
              taskError += " The temporary disable marker could not be removed: " +
                           rollbackError.message();
              return SettingsStatus::Indeterminate;
            }
            return replacement;
          }
          staging->keep();
          return SettingsStatus::Ok;
        },
        "The dictionary file was written, but the engine could not reload it: ", error);
    if (applied != SettingsStatus::Ok) {
      return applied;
    }

    const auto status = dictionaries_list(list, error);
    if (status != SettingsStatus::Ok) {
      return status;
    }
    for (const auto &entry : list.entries) {
      if (entry.name == name) {
        imported = entry;
        break;
      }
    }
    return SettingsStatus::Ok;
  }

  SettingsStatus settings_set_dictionary_enabled(const std::string &name, bool enabled,
                                                 DictionaryList &list,
                                                 std::string &error) override {
    namespace fs = std::filesystem;
    DictionaryList current;
    if (const auto status = dictionaries_list(current, error); status != SettingsStatus::Ok) {
      return status;
    }
    const auto found = std::find_if(current.entries.begin(), current.entries.end(),
                                    [&name](const DictionaryEntry &entry) {
                                      return entry.name == name;
                                    });
    if (found == current.entries.end()) {
      error = "No dictionary named \"" + name + "\" is installed.";
      return SettingsStatus::Invalid;
    }
    if (found->enabled == enabled) {
      list = std::move(current);
      return SettingsStatus::Ok;
    }

    const fs::path directory = dictionary_directory(true);
    const fs::path marker = dictionary_file(directory, name, ".dict.disable");
    std::error_code ec;
    if (!fs::create_directories(directory, ec) && !fs::is_directory(directory, ec)) {
      error = "The dictionary directory could not be created.";
      return SettingsStatus::Error;
    }
    // The marker and the reload are one step: a composition that starts in between must not
    // be able to have the dictionary set changed under it.
    const auto applied = dictionaries_apply_on_loop(
        [marker, enabled](std::string &taskError) {
          if (enabled) {
            // Enabling is the removal of the marker, so a marker that cannot be removed
            // leaves the dictionary disabled — and saying so is the only honest answer.
            std::error_code removeError;
            fs::remove(marker, removeError);
            if (removeError) {
              taskError = "The disable marker could not be removed: " + removeError.message();
              return SettingsStatus::Error;
            }
            return SettingsStatus::Ok;
          }
          std::ofstream out(marker, std::ios::binary | std::ios::trunc);
          out.close();
          if (!out) {
            taskError = "The disable marker could not be written.";
            return SettingsStatus::Error;
          }
          return SettingsStatus::Ok;
        },
        enabled ? "The dictionary was enabled, but the engine could not reload: "
                : "The dictionary was disabled, but the engine could not reload: ",
        error);
    if (applied != SettingsStatus::Ok) {
      return applied;
    }
    return dictionaries_list(list, error);
  }

  SettingsStatus settings_delete_dictionary(const std::string &name, DictionaryList &list,
                                            std::string &error) override {
    namespace fs = std::filesystem;
    DictionaryList current;
    if (const auto status = dictionaries_list(current, error); status != SettingsStatus::Ok) {
      return status;
    }
    const auto found = std::find_if(current.entries.begin(), current.entries.end(),
                                    [&name](const DictionaryEntry &entry) {
                                      return entry.name == name;
                                    });
    if (found == current.entries.end()) {
      error = "No dictionary named \"" + name + "\" is installed.";
      return SettingsStatus::Invalid;
    }
    if (found->source != "user") {
      error = "This dictionary ships with the package and cannot be deleted; disable it instead.";
      return SettingsStatus::Invalid;
    }

    const fs::path directory = dictionary_directory(true);
    const fs::path file = dictionary_file(directory, name, ".dict");
    const fs::path marker = dictionary_file(directory, name, ".dict.disable");
    auto markerProblem = std::make_shared<std::string>();
    const auto applied = dictionaries_apply_on_loop(
        [this, file, marker, markerProblem](std::string &taskError) {
          // Exclude the file from the upstream reload before trying to unlink it.
          // The addon's worker can still finish a read it already started.
          bool markerCreated = false;
          if (!ensure_dictionary_marker(marker, markerCreated, taskError)) {
            return SettingsStatus::Error;
          }
          auto restore = [&](SettingsStatus status) {
            if (!markerCreated) {
              return status;
            }
            std::error_code removeError;
            fs::remove(marker, removeError);
            if (removeError) {
              taskError += " The temporary disable marker could not be removed: " +
                           removeError.message();
              return SettingsStatus::Indeterminate;
            }
            std::string reloadError;
            if (reload_dictionaries_now(reloadError) != SettingsStatus::Ok) {
              taskError += " The engine could not restore the dictionary: " + reloadError;
              return SettingsStatus::Indeterminate;
            }
            return status;
          };
          if (reload_dictionaries_now(taskError) != SettingsStatus::Ok) {
            return restore(SettingsStatus::Error);
          }
          if (const auto deleted = delete_dictionary_file(file, dictionary_retry_budget, taskError);
              deleted != SettingsStatus::Ok) {
            return restore(deleted);
          }
          // Only now that the dictionary itself is gone does the marker go. It is a stale
          // marker for a file that no longer exists if this fails, so the result is reported
          // rather than hidden — the reload below still has to happen.
          std::error_code markerError;
          fs::remove(marker, markerError);
          if (markerError) {
            *markerProblem = markerError.message();
          }
          return SettingsStatus::Ok;
        },
        "The dictionary file was deleted, but the engine could not reload: ", error);
    if (applied != SettingsStatus::Ok) {
      return applied;
    }
    if (!markerProblem->empty()) {
      error = "The dictionary file was deleted, but its disable marker could not be removed: " +
              *markerProblem;
      return SettingsStatus::Indeterminate;
    }
    return dictionaries_list(list, error);
  }

  SettingsStatus settings_reload_dictionaries(DictionaryList &list, std::string &error) override {
    const auto applied = dictionaries_apply_on_loop(
        [](std::string &) { return SettingsStatus::Ok; },
        "The engine could not reload the dictionaries: ", error);
    if (applied != SettingsStatus::Ok) {
      return applied;
    }
    return dictionaries_list(list, error);
  }


  SettingsStatus settings_read_custom_phrases(CustomPhraseSnapshot &snapshot, std::string &error) override {
    auto result = std::make_shared<CustomPhraseSnapshot>();
    const auto status = invoke_settings(
        [result](std::string &message) { return read_custom_phrases(*result, message); },
        error, SettingsStatus::Timeout);
    if (status == SettingsStatus::Ok) {
      snapshot = std::move(*result);
    }
    return status;
  }

  SettingsStatus settings_save_custom_phrases(const std::string &revision,
                                              const std::vector<CustomPhraseRow> &rows,
                                              CustomPhraseSnapshot &snapshot,
                                              std::string &error) override {
    auto result = std::make_shared<CustomPhraseSnapshot>();
    const auto status = invoke_settings(
        [this, revision, rows, result](std::string &message) {
          if (has_active_composition_on_loop()) {
            message = "Finish or cancel the current composition before saving custom phrases.";
            return SettingsStatus::Busy;
          }
          return save_custom_phrases(*instance_, revision, rows, dictionary_retry_budget, *result, message);
        },
        error, SettingsStatus::Indeterminate);
    if (status == SettingsStatus::Ok) {
      snapshot = std::move(*result);
    }
    return status;
  }

  SettingsStatus settings_list_quick_phrase_sets(QuickPhraseSetList &list,
                                                 std::string &error) override {
    auto result = std::make_shared<QuickPhraseSetList>();
    const auto status = invoke_settings(
        [result](std::string &message) { return list_quick_phrase_sets(*result, message); },
        error, SettingsStatus::Timeout);
    if (status == SettingsStatus::Ok) {
      list = std::move(*result);
    }
    return status;
  }

  SettingsStatus settings_read_quick_phrase_set(const std::string &name,
                                                QuickPhraseSnapshot &snapshot,
                                                std::string &error) override {
    auto result = std::make_shared<QuickPhraseSnapshot>();
    const auto status = invoke_settings(
        [name, result](std::string &message) {
          return read_quick_phrase_set(name, *result, message);
        },
        error, SettingsStatus::Timeout);
    if (status == SettingsStatus::Ok) {
      snapshot = std::move(*result);
    }
    return status;
  }

  SettingsStatus settings_save_quick_phrase_set(const std::string &name,
                                                const std::string &revision,
                                                const std::vector<QuickPhraseEntry> &entries,
                                                QuickPhraseSnapshot &snapshot,
                                                std::string &error) override {
    auto result = std::make_shared<QuickPhraseSnapshot>();
    const auto status = invoke_settings(
        [this, name, revision, entries, result](std::string &message) {
          if (has_active_composition_on_loop()) {
            message = "Finish or cancel the current composition before saving quick phrases.";
            return SettingsStatus::Busy;
          }
          return save_quick_phrase_set(*instance_, name, revision, entries,
                                       dictionary_retry_budget, *result, message);
        },
        error, SettingsStatus::Indeterminate);
    if (status == SettingsStatus::Ok) {
      snapshot = std::move(*result);
    }
    return status;
  }

  SettingsStatus settings_restore_quick_phrase_set(const std::string &name,
                                                   QuickPhraseSnapshot &snapshot,
                                                   std::string &error) override {
    auto result = std::make_shared<QuickPhraseSnapshot>();
    const auto status = invoke_settings(
        [this, name, result](std::string &message) {
          if (has_active_composition_on_loop()) {
            message = "Finish or cancel the current composition before restoring quick phrases.";
            return SettingsStatus::Busy;
          }
          return restore_quick_phrase_set(*instance_, name, dictionary_retry_budget, *result,
                                          message);
        },
        error, SettingsStatus::Indeterminate);
    if (status == SettingsStatus::Ok) {
      snapshot = std::move(*result);
    }
    return status;
  }

  SettingsStatus settings_set_quick_phrase_set_enabled(const std::string &name, bool enabled,
                                                       QuickPhraseSetList &list,
                                                       std::string &error) override {
    auto result = std::make_shared<QuickPhraseSetList>();
    const auto status = invoke_settings(
        [this, name, enabled, result](std::string &message) {
          if (has_active_composition_on_loop()) {
            message =
                "Finish or cancel the current composition before enabling or disabling quick phrases.";
            return SettingsStatus::Busy;
          }
          return set_quick_phrase_set_enabled(*instance_, name, enabled, *result, message);
        },
        error, SettingsStatus::Indeterminate);
    if (status == SettingsStatus::Ok) {
      list = std::move(*result);
    }
    return status;
  }

private:
  // The roots the engine itself searches, expressed the same way: the per-user writable
  // data root, then whatever the package installed.
  static std::filesystem::path dictionary_directory(bool user) {
    const auto &standardPath = fcitx::StandardPaths::global();
    auto base = user ? standardPath.userDirectory(fcitx::StandardPathsType::PkgData)
                     : std::filesystem::path();
    if (base.empty()) {
      return {};
    }
    return base / "pinyin" / "dictionaries";
  }

  static std::filesystem::path path_from_utf8(const std::string &text) {
    if (text.empty()) {
      return {};
    }
    const int wideLength = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                               static_cast<int>(text.size()), nullptr, 0);
    if (wideLength <= 0) {
      return {};
    }
    std::wstring wide(static_cast<std::size_t>(wideLength), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(),
                        wideLength);
    return std::filesystem::path(wide);
  }

  static std::string wide_to_utf8(const std::wstring &text) {
    if (text.empty()) {
      return {};
    }
    const int narrowLength = WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                                 static_cast<int>(text.size()), nullptr, 0,
                                                 nullptr, nullptr);
    if (narrowLength <= 0) {
      return {};
    }
    std::string narrow(static_cast<std::size_t>(narrowLength), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), narrow.data(),
                        narrowLength, nullptr, nullptr);
    return narrow;
  }

  // A dictionary's file name is UTF-8 everywhere in this product — the protocol carries it
  // that way and so does the list. A `std::filesystem::path` built from a narrow string
  // reads those bytes in the ANSI code page instead, so a Chinese name would address a file
  // that does not exist (and create one that cannot be read back). Every path that carries a
  // user-supplied name therefore goes through the same conversion as the incoming path.
  static std::filesystem::path dictionary_file(const std::filesystem::path &directory,
                                               const std::string &name, const char *suffix) {
    const auto file = path_from_utf8(name + suffix);
    return file.empty() ? std::filesystem::path() : directory / file;
  }

  static bool ensure_dictionary_marker(const std::filesystem::path &marker, bool &created,
                                       std::string &error) {
    const HANDLE handle = CreateFileW(marker.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle != INVALID_HANDLE_VALUE) {
      CloseHandle(handle);
      created = true;
      return true;
    }
    const DWORD reason = GetLastError();
    if (reason == ERROR_FILE_EXISTS || reason == ERROR_ALREADY_EXISTS) {
      const auto attributes = GetFileAttributesW(marker.c_str());
      if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        created = false;
        return true;
      }
    }
    error = "The disable marker could not be written: " +
            std::error_code(static_cast<int>(reason), std::system_category()).message();
    return false;
  }

  static bool is_user_dictionary_path(const std::filesystem::path &file) {
    std::error_code ec;
    const auto userDirectory = dictionary_directory(true);
    if (userDirectory.empty()) {
      return false;
    }
    const auto user = std::filesystem::weakly_canonical(userDirectory, ec);
    if (ec) {
      return false;
    }
    const auto parent = std::filesystem::weakly_canonical(file.parent_path(), ec);
    if (ec) {
      return false;
    }
    return _wcsicmp(user.wstring().c_str(), parent.wstring().c_str()) == 0;
  }

  SettingsStatus dictionaries_list(DictionaryList &list, std::string &error) {
    auto &standardPath = fcitx::StandardPaths::global();
    // The engine compares the *dictionary file name* against the marker's stem, so the
    // marker for `foo.dict` is `foo.dict.disable` and its stem is `foo.dict`. Both sides
    // use that name here, which is also what the official dict manager writes.
    std::unordered_set<std::filesystem::path> disabled;
    for (const auto &item : standardPath.locate(
             fcitx::StandardPathsType::PkgData, "pinyin/dictionaries",
             fcitx::pathfilter::extension(".disable"))) {
      disabled.insert(item.first.stem());
    }

    DictionaryList result;
    for (const auto &item : standardPath.locate(
             fcitx::StandardPathsType::PkgData, "pinyin/dictionaries",
             fcitx::pathfilter::extension(".dict"))) {
      const auto &fileName = item.first;
      const auto &path = item.second;
      std::error_code ec;
      const auto size = std::filesystem::file_size(path, ec);
      result.entries.push_back(
          DictionaryEntry{wide_to_utf8(fileName.stem().wstring()),
                          is_user_dictionary_path(path) ? "user" : "bundled",
                          disabled.find(fileName) == disabled.end(),
                          ec ? 0 : static_cast<std::uint64_t>(size)});
    }
    // `locate` already collapses one name to the highest-priority root, which is the file
    // the engine loads; the order it returns is a map order, so make it readable.
    std::sort(result.entries.begin(), result.entries.end(),
              [](const DictionaryEntry &a, const DictionaryEntry &b) { return a.name < b.name; });
    list = std::move(result);
    error.clear();
    return SettingsStatus::Ok;
  }

  // The file an import converts into before anything installed is touched. Two properties
  // matter. The engine's own filter is `*.dict`, so a half-written staging file must not
  // carry that extension: it can then never be loaded as a dictionary. And its name must be
  // one no dictionary can have, because `.<name>.import.dict` was a legal dictionary name —
  // an import could overwrite it, and a failed import could delete it. The file is created
  // exclusively so two imports never share one, and only the file this object created is
  // ever removed.
  class StagingFile {
  public:
    StagingFile() = default;
    StagingFile(const StagingFile &) = delete;
    StagingFile &operator=(const StagingFile &) = delete;
    ~StagingFile() {
      if (!kept_ && !path_.empty()) {
        std::error_code ignored;
        std::filesystem::remove(path_, ignored);
      }
    }

    bool create(const std::filesystem::path &directory, std::string &error) {
      for (unsigned attempt = 0; attempt < 16; ++attempt) {
        std::wstring name = L"fusion-import-";
        name += std::to_wstring(GetCurrentProcessId());
        name += L"-";
        name += std::to_wstring(GetTickCount64());
        name += L"-";
        name += std::to_wstring(attempt);
        name += L".tmp";
        const auto candidate = directory / name;
        const HANDLE handle = CreateFileW(candidate.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                          FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle != INVALID_HANDLE_VALUE) {
          CloseHandle(handle);
          path_ = candidate;
          return true;
        }
        const DWORD failure = GetLastError();
        if (failure != ERROR_FILE_EXISTS && failure != ERROR_ALREADY_EXISTS) {
          break;
        }
      }
      error = "A staging file for the converted dictionary could not be created.";
      return false;
    }

    const std::filesystem::path &path() const { return path_; }
    void keep() { kept_ = true; }

  private:
    std::filesystem::path path_;
    bool kept_ = false;
  };

  // The part of a dictionary change that must not be interrupted. Reading and converting
  // happen before this; what runs here is the composition check, the change on disk and the
  // engine's reload, in one event-loop callback, so a key that starts a composition cannot
  // land between them. A live composition stops the whole thing while nothing on disk has
  // been touched yet, which leaves both the dictionary and its marker as they were.
  //
  // `change` is taken by value: the scheduled task outlives this call when the loop does not
  // reach it in time, so it must not hold a reference to anything on this stack.
  SettingsStatus dictionaries_apply_on_loop(
      std::function<SettingsStatus(std::string &)> change, const char *reload_failure,
      std::string &error) {
    return invoke_settings(
        [this, change = std::move(change), reload_failure](std::string &taskError) {
          if (has_active_composition_on_loop()) {
            taskError = "A composition is in progress. Reloading dictionaries would change the "
                        "candidate source under it, so nothing was changed; finish or cancel the "
                        "composition and try again.";
            return SettingsStatus::Busy;
          }
          if (const auto changed = change(taskError); changed != SettingsStatus::Ok) {
            return changed;
          }
          if (const auto reloaded = reload_dictionaries_now(taskError);
              reloaded != SettingsStatus::Ok) {
            taskError = std::string(reload_failure) + taskError;
            return SettingsStatus::Indeterminate;
          }
          return SettingsStatus::Ok;
        },
        error, SettingsStatus::Indeterminate);
  }

  // The addon instance is the PinyinEngine itself (pinyinenginefactory.cpp returns it from
  // `create`), so its `dictmanager` sub-config is the same call the official Qt dict
  // manager makes when it closes. Called on the event loop, from the callback above.
  SettingsStatus reload_dictionaries_now(std::string &error) {
    auto *addon = instance_->addonManager().addon("pinyin", true);
    if (!addon) {
      error = "The pinyin addon is not available in this Host.";
      return SettingsStatus::Error;
    }
    fcitx::RawConfig config;
    addon->setSubConfig("dictmanager", config);
    return SettingsStatus::Ok;
  }

  enum class SettingsTaskPhase : int { Queued, Running, Cancelled, Done };
  struct SettingsTaskState {
    std::atomic<SettingsTaskPhase> phase{SettingsTaskPhase::Queued};
    std::promise<void> completed;
    SettingsStatus status = SettingsStatus::Error;
    std::string error;
  };

  SettingsStatus invoke_settings(const std::function<SettingsStatus(std::string &)> &function,
                                 std::string &error, SettingsStatus running_timeout_status) {
    bool expected = false;
    if (!settings_pending_.compare_exchange_strong(expected, true)) {
      error = "Another settings request is already in progress.";
      return SettingsStatus::Busy;
    }
    if (!healthy()) {
      settings_pending_ = false;
      error = "The Fusion Host backend is unavailable.";
      return SettingsStatus::Error;
    }

    auto task = std::make_shared<SettingsTaskState>();
    auto ready = task->completed.get_future();
    {
      std::lock_guard dispatch(dispatch_);
      if (!instance_ || !healthy()) {
        settings_pending_ = false;
        error = "The Fusion Host backend is shutting down.";
        return SettingsStatus::Error;
      }
      instance_->eventDispatcher().schedule([this, task, function] {
        auto phase = SettingsTaskPhase::Queued;
        if (!task->phase.compare_exchange_strong(phase, SettingsTaskPhase::Running)) {
          // The requester cancelled before this callback reached the loop; no
          // Fcitx touch or late settings mutation is permitted.
          settings_pending_ = false;
          return;
        }
        try {
          task->status = function(task->error);
        } catch (const std::exception &exception) {
          task->status = SettingsStatus::Error;
          task->error = exception.what();
        } catch (...) {
          task->status = SettingsStatus::Error;
          task->error = "The Fcitx settings operation failed.";
        }
        task->phase = SettingsTaskPhase::Done;
        try {
          task->completed.set_value();
        } catch (...) {
        }
        settings_pending_ = false;
      });
    }

    if (ready.wait_for(request_wait) != std::future_status::ready) {
      auto phase = SettingsTaskPhase::Queued;
      if (task->phase.compare_exchange_strong(phase, SettingsTaskPhase::Cancelled)) {
        error = "The settings request timed out before it reached the Fcitx event loop.";
        return SettingsStatus::Timeout;
      }
      if (task->phase == SettingsTaskPhase::Running) {
        error = "The Host did not confirm whether the settings request completed. Reload before retrying.";
        // Keep settings_pending_ set until the event-loop task completes, fencing
        // retries while a prior mutation may still be running.
        return running_timeout_status;
      }
      if (task->phase == SettingsTaskPhase::Done) {
        ready.wait(); // the loop published Done immediately before fulfilling the promise
      }
    }
    error = task->error;
    return task->status;
  }

  // A buffer the user is still building, or work this Host still owes the frontend.
  //
  // A non-empty candidate panel on its own is not a composition. `InputPanel::empty()` is the
  // stricter question — it is false while any candidate, auxiliary text or preedit is set — so
  // asking it would refuse a save for as long as a panel happens to be on screen, including a
  // prediction shown before anything was typed and a list left over after a commit. What the
  // two engine setters below actually destroy is the preedit, and what the ordered barrier
  // protects is work the frontend is still waiting for, so those are the two questions asked
  // here. Anything that ends a real composition ends its preedit first.
  //
  // R51: "is somebody still typing" is not the whole answer the user needs; which of the two
  // questions above is true, and in which process, is what makes the wait actionable. `busy` is
  // exactly what this function used to return, so the gate itself does not change.
  composition_holder composition_holder_on_loop() const {
    composition_holder holder;
    for (const auto &[id, context] : contexts_) {
      if (!context->inputPanel().clientPreedit().empty() ||
          !context->inputPanel().preedit().empty()) {
        holder.busy = true;
        holder.condition = "preedit";
        holder.pid = owner_of(id);
        break;
      }
      if (context->hasPendingEventsStrictOrder()) {
        holder.busy = true;
        holder.condition = "pending-events";
        holder.pid = owner_of(id);
        break;
      }
    }
    return holder;
  }

  bool has_active_composition_on_loop() const { return composition_holder_on_loop().busy; }

  std::uint32_t owner_of(std::uint64_t context) const {
    const auto owner = owners_.find(context);
    return owner == owners_.end() ? 0 : owner->second.pid;
  }
  // R52: the id the owning client used for this context. The Host's own id is the one the client
  // never sees, so an engine-state line has to carry the client's to be readable next to the TIP
  // log; it is recorded once, at the bind that brought the context into use.
  std::uint64_t client_context_of(std::uint64_t context) const {
    const auto owner = owners_.find(context);
    return owner == owners_.end() ? 0 : owner->second.client_context;
  }

  SettingsStatus traditional_config(const SettingsValue *submitted, SettingsSnapshot &snapshot,
                                    std::string &error) {
    auto values = std::make_shared<SettingsValue>();
    auto update = submitted ? std::make_shared<SettingsValue>(*submitted) : nullptr;
    auto status = invoke_settings([this, update, values](std::string &message) {
      if (update) {
        auto result = traditional_.update(instance_->addonManager(), *update, message);
        if (result != SettingsStatus::Ok)
          return result;
      }
      *values = traditional_.state;
      return SettingsStatus::Ok;
    }, error, submitted ? SettingsStatus::Indeterminate : SettingsStatus::Timeout);
    if (status == SettingsStatus::Ok)
      snapshot.values = std::move(*values);
    return status;
  }

  SettingsStatus application_config(const std::string &uri, const SettingsValue *submitted,
                                    SettingsSnapshot &snapshot, std::string &error) {
    const bool recent = uri == ipc::recent_uri;
    std::optional<entry::Rules> expected, next;
    if (submitted) {
      const auto &fields = submitted->entries;
      if (recent || !submitted->is_map || fields.size() != 2 ||
          !fields.contains("Expected") || !fields.contains("Next"))
        return SettingsStatus::Invalid;
      expected = entry::Rules::parse(fields.at("Expected"));
      next = entry::Rules::parse(fields.at("Next"), &error);
      if (!expected || !next)
        return SettingsStatus::Invalid;
    }
    auto values = std::make_shared<SettingsSnapshot>();
    auto status = invoke_settings([this, recent, expected, next, values](std::string &) {
      auto &policy = visits_.policy;
      if (next) {
        if (!policy.rules.equivalent(*expected))
          return SettingsStatus::Conflict;
        if (!policy.migrate(instance_->globalConfig()) || !policy.save(*next))
          return SettingsStatus::Error;
        visits_.change_rules(*next, contexts_);
      }
      if (recent)
        values->values = policy.applications();
      else
        *values = policy.snapshot();
      return SettingsStatus::Ok;
    }, error, submitted ? SettingsStatus::Indeterminate : SettingsStatus::Timeout);
    if (status == SettingsStatus::Ok)
      snapshot = std::move(*values);
    return status;
  }

  SettingsStatus read_global_settings_on_loop(SettingsSnapshot &snapshot, std::string &error) {
    const auto &global = instance_->globalConfig();
    fcitx::RawConfig values;
    global.save(values);
    snapshot.values = raw_config_to_settings_value(values);
    snapshot.types = dump_settings_description(global.config());
    for (auto &type : snapshot.types)
      for (auto &option : type.options)
        if (option.name == "ActiveByDefault")
          option.default_value = SettingsValue::string(entry::windows_default);
    (void)error;
    return SettingsStatus::Ok;
  }

  // The official D-Bus controller apply step for fcitx://config/global
  // (dbusmodule.cpp:425-432) is a partial load onto the live GlobalConfig, safeSave, and
  // reloadConfig only if the save succeeded. That order has a state the product must not
  // have: a refused write leaves the live object holding a value the file does not have, so
  // GetConfig reports it, the derived state (hotkeys, preedit default, property policy) is
  // never refreshed, and resubmitting the same change matches the "nothing changed" branch
  // and reports success without writing. Here the write therefore happens against a
  // throwaway GlobalConfig first, and the live object is touched only once the file is on
  // disk, exactly as the candidate-presentation apply does it.
  //
  // A fresh object is used rather than a copy: `GlobalConfig` owns sub-configurations whose
  // options carry their owner pointer, and this change has no reason to ask what copying one
  // means. `load` into a default-constructed instance is the path startup uses, and
  // `safeSave` on it is the same call the official sequence makes on the live one — same
  // serialization, same filtered output (an option left at its default is simply absent, so
  // a cleared value stays cleared), same file and same atomic replace.
  //
  // The submitted tree is merged onto the current values first (same delta/no-change path as
  // an input-method page), so a partial load never resets an unexposed option to its default,
  // and a no-change Apply calls neither load nor safeSave nor reloadConfig and touches no
  // file.
  //
  // No composition gate: reloadConfig does not reset an input context — it re-reads the file,
  // re-applies ShareInputState and the preedit default, re-arms the autosave period and posts
  // GlobalConfigReloadedEvent — and the Pinyin engine is not one of that event's listeners
  // (chinese-addons `pinyin.cpp` has no GlobalConfigReloaded handler), so a composition that
  // is live in another context keeps its buffer and its candidates. A page whose apply would
  // end a composition is refused, not this one.
  SettingsStatus apply_global_settings_on_loop(const SettingsValue &submitted,
                                               SettingsSnapshot &snapshot, std::string &error) {
    SettingsSnapshot current;
    if (const auto status = read_global_settings_on_loop(current, error);
        status != SettingsStatus::Ok) {
      return status;
    }
    if (current.types.empty()) {
      error = "Fcitx returned no schema for the global configuration.";
      return SettingsStatus::Error;
    }
    SettingsValue merged = current.values;
    if (!merge_schema_values(current.types, current.types.front().name, submitted, merged,
                             error)) {
      return SettingsStatus::Invalid;
    }
    if (merged == current.values) {
      snapshot = std::move(current);
      return SettingsStatus::Ok;
    }
    fcitx::RawConfig raw;
    if (!settings_value_fill_raw_config(merged, raw)) {
      error = "The global settings value tree is malformed.";
      return SettingsStatus::Invalid;
    }
    fcitx::GlobalConfig candidate;
    candidate.load(raw, /*partial=*/true);
    if (!visits_.policy.migrate(instance_->globalConfig()) || !candidate.safeSave()) {
      error = "Fcitx could not save the global configuration; nothing was changed, so the "
              "same change can be retried.";
      return SettingsStatus::Error;
    }
    // Persisted. Publish the same tree to the object the Host reads from, then let Fcitx
    // derive everything that depends on it, so the file, what GetConfig reports and what the
    // hotkeys and preedit default actually do cannot disagree — including when the write
    // failed, where none of the three moves.
    const auto previous_sharing = entry::sharing(instance_->globalConfig());
    instance_->globalConfig().load(raw, /*partial=*/true);
    instance_->reloadConfig();
    entry::Policy::isolate(*instance_);
    if (previous_sharing != entry::sharing(instance_->globalConfig()))
      visits_.changed_sharing();
    return read_global_settings_on_loop(snapshot, error);
  }

  // The candidate-presentation configuration is the same write-then-publish sequence as the
  // global one, minus reloadConfig: no addon caches this value, so the save plus the
  // in-memory update below is the whole apply. Nothing here touches the engine, and the
  // merge/no-change path is shared, so an Apply with nothing changed writes no file.
  SettingsStatus read_presentation_settings_on_loop(SettingsSnapshot &snapshot,
                                                    std::string &error) {
    fcitx::RawConfig values;
    presentation_config_.save(values);
    snapshot.values = raw_config_to_settings_value(values);
    snapshot.types = dump_settings_description(presentation_config_);
    (void)error;
    return SettingsStatus::Ok;
  }

  SettingsStatus apply_presentation_settings_on_loop(const SettingsValue &submitted,
                                                     SettingsSnapshot &snapshot,
                                                     std::string &error) {
    SettingsSnapshot current;
    if (const auto status = read_presentation_settings_on_loop(current, error);
        status != SettingsStatus::Ok) {
      return status;
    }
    if (current.types.empty()) {
      error = "Fcitx returned no schema for the candidate-presentation configuration.";
      return SettingsStatus::Error;
    }
    SettingsValue merged = current.values;
    if (!merge_schema_values(current.types, current.types.front().name, submitted, merged,
                             error)) {
      return SettingsStatus::Invalid;
    }
    if (merged == current.values) {
      snapshot = std::move(current);
      return SettingsStatus::Ok;
    }
    fcitx::RawConfig raw;
    if (!settings_value_fill_raw_config(merged, raw)) {
      error = "The candidate-presentation settings value tree is malformed.";
      return SettingsStatus::Invalid;
    }
    // The write happens against a throwaway configuration, and the value is published to the
    // live object only after the file is safely on disk. Loading the live object first and
    // saving afterwards would let a failed write leave the Host reporting a value it never
    // persisted: GetConfig would return the new layout, the projection would still use the
    // old one, and — worse — resubmitting the same change would then match the "nothing
    // changed" branch and report success without writing anything. Ordering the publish
    // after the write removes that state instead of trying to roll it back.
    //
    // A fresh object is used rather than copying the live one: the generated copy semantics
    // exist, but copying an object whose options carry an owner pointer is a question this
    // change has no reason to ask. `load` into a default-constructed instance is the same
    // path startup already uses, and it validates the raw tree exactly once, before any I/O.
    //
    // No composition gate either. Unlike the two engine pages below, nothing stored here is
    // read by a running composition: the layout and the font are read once per projected
    // page, so a panel already on screen keeps its geometry and its contents until the next
    // projection — which is the first moment a new value could be drawn at all. A click
    // already in flight therefore still names the candidate the user saw: the action is
    // fenced to the displayed page and bounded by its entry count (semantic.cpp,
    // begin_candidate_action), and this path changes neither the engine's list nor that page.
    // Refusing the save instead would only ask the user to finish a word they had already
    // typed.
    CandidatePresentationConfig candidate;
    candidate.load(raw, /*partial=*/true);
    // `Configuration::load` returns void and leaves an option whose value fails its own
    // constraint (a font size outside 6..48, say) at the default. Writing that would report
    // success for a number that was never stored, so the submitted size is compared with the
    // one the schema actually accepted, and a value that did not survive is refused before
    // anything is written. The bounds themselves stay in the schema, not here.
    // The merged tree is keyed by option name; the schema types may add a level, so the
    // leaf is looked for at both depths rather than assumed to sit at one of them.
    const auto size_leaf = [](const SettingsValue &value) -> const SettingsValue * {
      if (!value.is_map)
        return nullptr;
      const auto leaf = value.entries.find("FontSize");
      return leaf != value.entries.end() ? &leaf->second : nullptr;
    };
    const SettingsValue *requested_size = size_leaf(merged);
    for (const auto &child : merged.entries) {
      if (requested_size != nullptr)
        break;
      requested_size = size_leaf(child.second);
    }
    if (requested_size != nullptr) {
      int size = 0;
      const auto &text = requested_size->scalar;
      const auto parsed = std::from_chars(text.data(), text.data() + text.size(), size);
      if (parsed.ec != std::errc() || parsed.ptr != text.data() + text.size() ||
          candidate.font_size.value() != size) {
        error = "The candidate font size is outside the range this configuration accepts; "
                "nothing was changed.";
        return SettingsStatus::Invalid;
      }
    }
    if (!fcitx::safeSaveAsIni(candidate, candidate_presentation_config_path)) {
      error = "Fcitx could not save the candidate-presentation configuration; nothing was "
              "changed, so the same change can be retried.";
      return SettingsStatus::Error;
    }
    // Persisted. Publish the same raw tree to the object the Host reads from, then derive the
    // effective layout from it, so the stored value, what GetConfig reports and what the next
    // projected page uses cannot disagree — including when the write failed, where none of
    // the three moves.
    presentation_config_.load(raw, /*partial=*/true);
    candidate_preference_.store(
        presentation_config_.layout.value());
    candidate_font_.store(candidate_font_for(presentation_config_));
    return read_presentation_settings_on_loop(snapshot, error);
  }

  // Only expose the pairing switch. The map uses a separate addon subconfiguration.
  SettingsStatus punctuation_options_on_loop(const SettingsValue *submitted,
                                              SettingsSnapshot &snapshot, std::string &error) {
    constexpr char key[] = "TypePairedPunctuationsTogether";
    auto *addon = instance_->addonManager().addon("punctuation", true);
    const auto *config = addon ? addon->getConfig() : nullptr;
    if (!config)
      return SettingsStatus::Unsupported;
    snapshot.types = dump_settings_description(*config);
    if (snapshot.types.empty())
      return SettingsStatus::Unsupported;
    snapshot.types.resize(1);
    auto &options = snapshot.types.front().options;
    std::erase_if(options, [&](const auto &option) { return option.name != key; });
    fcitx::RawConfig raw;
    config->save(raw);
    auto field = raw.get(key);
    if (options.size() != 1 || !field)
      return SettingsStatus::Unsupported;
    snapshot.values.entries[key] = SettingsValue::string(field->value());
    if (!submitted)
      return SettingsStatus::Ok;
    auto merged = snapshot.values;
    if (!merge_schema_values(snapshot.types, snapshot.types.front().name, *submitted, merged, error))
      return SettingsStatus::Invalid;
    if (merged == snapshot.values)
      return SettingsStatus::Ok;
    // setConfig publishes before its unchecked save. Stage the addon's complete
    // tree instead, preserving implicit defaults and every unrelated option.
    const auto &value = merged.entries.at(key);
    if (value.scalar != "True" && value.scalar != "False") {
      error = "Expected a Boolean punctuation option.";
      return SettingsStatus::Invalid;
    }
    field->setValue(value.scalar);
    field->setImplicit(value == options.front().default_value);
    if (!fcitx::safeSaveAsIni(raw, "conf/punctuation.conf")) {
      error = "Could not save punctuation settings.";
      return SettingsStatus::Error;
    }
    addon->reloadConfig();
    fcitx::RawConfig saved;
    config->save(saved);
    auto actual = saved.get(key);
    if (!actual || actual->value() != value.scalar)
      return SettingsStatus::Error;
    snapshot.values = std::move(merged);
    return SettingsStatus::Ok;
  }

  // The zh_CN punctuation map is an official addon sub-configuration, not a Fusion file. The
  // D-Bus controller reaches it with getSubConfig/setSubConfig; the Host reads it the same way
  // and saves it through the addon's checked entry point, which is the only place a map is
  // validated, serialized and written. The schema's DefaultValue is the shipped punc.mb.zh_CN
  // table, which is what "restore defaults" submits — no second copy of the table is kept in
  // this repository.
  SettingsStatus read_punctuation_settings_on_loop(SettingsSnapshot &snapshot,
                                                   std::string &error) {
    auto *addon = instance_->addonManager().addon("punctuation", true);
    if (!addon) {
      error = "The Fcitx punctuation addon is not available.";
      return SettingsStatus::Unsupported;
    }
    const auto *config = addon->getSubConfig(punctuation_sub_path);
    if (!config) {
      error = "The Fcitx zh_CN punctuation map is not available.";
      return SettingsStatus::Unsupported;
    }
    fcitx::RawConfig values;
    config->save(values);
    snapshot.values = raw_config_to_settings_value(values);
    snapshot.types = dump_settings_description(*config);
    return SettingsStatus::Ok;
  }

  // The wire shape is an indexed map of {Key, Mapping, AltMapping} rows. Fcitx writes the
  // same order and keeps repeated keys, so neither sorting nor de-duplication belongs here.
  // Everything else about the table — whether a row can be stored at all, how a row becomes a
  // line, and when the canonical file is replaced — belongs to the addon. This file therefore
  // holds no punctuation serializer, no canonical path and no rollback: it shapes and merges
  // the submitted value, then asks the addon for one checked save.
  SettingsStatus apply_punctuation_settings_on_loop(const SettingsValue &submitted,
                                                    SettingsSnapshot &snapshot,
                                                    std::string &error) {
    SettingsSnapshot current;
    if (const auto status = read_punctuation_settings_on_loop(current, error);
        status != SettingsStatus::Ok) {
      return status;
    }
    if (current.types.empty()) {
      error = "Fcitx returned no schema for the zh_CN punctuation map.";
      return SettingsStatus::Error;
    }
    SettingsValue merged = current.values;
    if (!merge_schema_values(current.types, current.types.front().name, submitted, merged,
                             error)) {
      return SettingsStatus::Invalid;
    }
    // Compare through the schema's list boundary. This is what lets a deliberately empty
    // Entries list be saved: the written value is an empty map, the Host reads back the empty
    // scalar Fcitx uses for the same table, and only these two forms are treated as equal.
    const auto comparable =
        normalize_empty_list_values(current.types, current.types.front().name, merged);
    if (comparable == current.values) {
      snapshot = std::move(current);
      return SettingsStatus::Ok;
    }
    fcitx::RawConfig raw;
    if (!settings_value_fill_raw_config(merged, raw)) {
      error = "The zh_CN punctuation settings value tree is malformed.";
      return SettingsStatus::Invalid;
    }
    auto *addon = instance_->addonManager().addon("punctuation", true);
    if (!addon) {
      error = "The Fcitx punctuation addon is not available.";
      return SettingsStatus::Unsupported;
    }
    // One checked call. The addon prepares the complete replacement beside the live profile,
    // refuses a map whose rows it cannot store, persists once through its own serializer and
    // Fcitx's atomic save, and only then publishes the live map. Its answer separates "this
    // map cannot be stored" from "Fcitx could not write it", and in both cases the canonical
    // file and the live map still hold the previous table — which is why nothing here needs
    // to read the canonical file or send a previous table back.
    const auto saved =
        addon->call<fcitx::IPunctuation::setSubConfigChecked>(punctuation_sub_path, raw);
    switch (saved) {
      case fcitx::PunctuationMapSaveResult::Ok:
        break;
      case fcitx::PunctuationMapSaveResult::Invalid:
        error = "Fcitx cannot store a row in the zh_CN punctuation map: a key or mapping it "
                "would drop, a key that is not one character, or a column holding a space. "
                "The previous map is unchanged.";
        return SettingsStatus::Invalid;
      case fcitx::PunctuationMapSaveResult::SaveFailed:
        error = "Fcitx could not save the zh_CN punctuation map. The previous map is "
                "unchanged, so the same change can be retried.";
        return SettingsStatus::Error;
      case fcitx::PunctuationMapSaveResult::UnknownLanguage:
        error = "The Fcitx zh_CN punctuation map is not available.";
        return SettingsStatus::Unsupported;
    }
    SettingsSnapshot reread;
    if (const auto status = read_punctuation_settings_on_loop(reread, error);
        status != SettingsStatus::Ok) {
      return status;
    }
    // The save is already on disk, so the live map must report exactly those rows. This is
    // what lets an Ok answer mean "the submitted table is stored" rather than "a call
    // returned"; it is not a substitute for the addon's own check.
    if (reread.values != comparable) {
      error = "Fcitx saved the zh_CN punctuation map but reports different rows than the "
              "ones submitted. Reopen this page to see the stored table.";
      return SettingsStatus::Error;
    }
    snapshot = std::move(reread);
    return SettingsStatus::Ok;
  }

  SettingsStatus read_settings_on_loop(const std::string &method, SettingsSnapshot &snapshot,
                                       std::string &error) {
    const auto *entry = instance_->inputMethodManager().entry(method);
    auto *engine = instance_->inputMethodEngine(method);
    if (!entry || !entry->isConfigurable() || !engine) {
      error = "The requested input-method configuration is unavailable.";
      return SettingsStatus::Unsupported;
    }
    const auto *configuration = engine->getConfigForInputMethod(*entry);
    if (!configuration) {
      error = "Fcitx did not provide this input method's configuration.";
      return SettingsStatus::Error;
    }
    fcitx::RawConfig values;
    configuration->save(values);
    snapshot.values = raw_config_to_settings_value(values);
    snapshot.types = dump_settings_description(*configuration);
    return SettingsStatus::Ok;
  }

  SettingsStatus apply_settings_on_loop(const std::string &method,
                                        const SettingsValue &submitted,
                                        SettingsSnapshot &snapshot, std::string &error) {
    SettingsSnapshot current;
    auto status = read_settings_on_loop(method, current, error);
    if (status != SettingsStatus::Ok) {
      return status;
    }
    if (current.types.empty()) {
      error = "Fcitx returned no schema for this input method.";
      return SettingsStatus::Error;
    }
    SettingsValue merged = current.values;
    if (!merge_schema_values(current.types, current.types.front().name, submitted, merged, error)) {
      return SettingsStatus::Invalid;
    }
    if (merged == current.values) {
      // A no-change Apply must not call an engine setter or touch learning files.
      snapshot = std::move(current);
      return SettingsStatus::Ok;
    }
    // This is the one page that cannot be written without being applied, and cannot be
    // applied while a composition is live. `setConfigForInputMethod` is the engine's own
    // setter: PinyinEngine::setConfig loads the tree, saves conf/pinyin.conf and calls
    // populateConfig, and populateConfig always installs a freshly constructed
    // `ShuangpinProfile` (chinese-addons `pinyin.h`/`pinyin.cpp`). libime's PinyinIME
    // compares that shared_ptr and emits `optionChanged`, and PinyinContext connects that
    // signal to `clear()` (`libime/pinyin/pinyincontext.cpp:432`), so every composing
    // context in the Host loses the buffer the user was typing. There is no official call
    // that persists this configuration without publishing it, and holding the submitted tree
    // in Host memory instead would be neither the official store nor a save. So the request
    // is refused while a composition is live, with the reason named rather than "busy".
    if (const auto holder = composition_holder_on_loop(); holder.busy) {
      error = busy_holder(holder) +
              "This Pinyin/Shuangpin setting can only be stored by the engine's own setter, "
              "which clears every composing context, and there is no official way to store it "
              "without applying it. Nothing was written.";
      return SettingsStatus::Busy;
    }
    const auto *entry = instance_->inputMethodManager().entry(method);
    auto *engine = instance_->inputMethodEngine(method);
    if (!entry || !engine) {
      error = "The input method stopped being available before the settings were applied.";
      return SettingsStatus::Unsupported;
    }
    fcitx::RawConfig raw;
    if (!settings_value_fill_raw_config(merged, raw)) {
      error = "The settings value tree is malformed.";
      return SettingsStatus::Invalid;
    }
    engine->setConfigForInputMethod(*entry, raw);
    return read_settings_on_loop(method, snapshot, error);
  }

  SettingsStatus selection_on_loop(SettingsSelection &selection, std::string &error) {
    const auto &group = instance_->inputMethodManager().currentGroup();
    selection = {};
    for (const char *name : {"pinyin", "shuangpin"}) {
      if (instance_->inputMethodManager().entry(name)) {
        selection.available.emplace_back(name);
      }
    }
    if (!group.defaultInputMethod().empty()) {
      const auto &selected = group.defaultInputMethod();
      if (selected == "pinyin" || selected == "shuangpin") {
        // DefaultIM is the method a bound context resolves to; Items/0 is the
        // group's other slot (see group_items_with_off_slot).
        selection.selected = selected;
      }
    }
    if (selection.available.empty()) {
      error = "This Host has no Pinyin or Shuangpin input method available.";
      return SettingsStatus::Unsupported;
    }
    return SettingsStatus::Ok;
  }

  // The input methods this packaged runtime defines. The Host registers only the
  // Pinyin and Shuangpin engines, so the manageable set is those names where an
  // entry actually exists; a name outside it is not exposed and is refused on
  // write (see im_list.hpp), rather than silently dropped by setGroup.
  std::vector<std::string> available_method_names_on_loop() const {
    auto &manager = instance_->inputMethodManager();
    std::vector<std::string> names;
    for (const char *name : {"pinyin", "shuangpin"}) {
      if (manager.entry(name)) {
        names.emplace_back(name);
      }
    }
    return names;
  }

  // Reads the current group's ordered membership using official semantics:
  // enabled = the group's Items after the off slot at Items/0, active = DefaultIM
  // (the method a bound context resolves to), fallback = DefaultIM,
  // available = the methods this runtime defines.
  SettingsStatus im_list_on_loop(ImList &list, std::string &error) {
    const auto &group = instance_->inputMethodManager().currentGroup();
    list = {};
    list.available = available_method_names_on_loop();
    if (list.available.empty()) {
      error = "This Host has no Pinyin or Shuangpin input method available.";
      return SettingsStatus::Unsupported;
    }
    for (const auto &item : selection::group_enabled_items(group_items(group))) {
      if (std::find(list.available.begin(), list.available.end(), item.name) !=
          list.available.end()) {
        list.enabled.push_back(item.name);
      }
    }
    if (!list.enabled.empty()) {
      list.active = list.enabled.front();
    }
    list.fallback = group.defaultInputMethod();
    return SettingsStatus::Ok;
  }

  // Writes an ordered enabled list back through the official setGroup/save path.
  // The pure validator refuses an empty list and any unavailable name; a no-change
  // Apply neither touches the composition guard nor calls save (no file writes);
  // each retained entry keeps its keyboard layout and the group's existing
  // DefaultIM is carried to setDefaultInputMethod so Fcitx preserves the fallback.
  SettingsStatus apply_im_list_on_loop(const std::vector<std::string> &requested, ImList &out,
                                       std::string &error) {
    auto &manager = instance_->inputMethodManager();
    const auto available = available_method_names_on_loop();
    if (available.empty()) {
      error = "This Host has no Pinyin or Shuangpin input method available.";
      return SettingsStatus::Unsupported;
    }
    const auto &current_group = manager.currentGroup();
    const auto plan =
        selection::plan_im_list_update(requested, available, current_group.defaultInputMethod());
    if (!plan) {
      error = "The input-method list must contain at least one method this Host defines, and every "
              "entry must be available.";
      return SettingsStatus::Invalid;
    }
    // No-change short-circuit: the same enabled list, in the same order, still
    // leaving Items/0 as the group's other slot, persists nothing.
    const auto current_enabled = [&] {
      std::vector<std::string> names;
      for (const auto &item : selection::group_enabled_items(group_items(current_group))) {
        if (std::find(available.begin(), available.end(), item.name) != available.end()) {
          names.push_back(item.name);
        }
      }
      return names;
    }();
    if (current_enabled == plan->methods &&
        current_group.defaultInputMethod() == plan->methods.front()) {
      return im_list_on_loop(out, error);
    }
    // Refused while a composition is live, and for a reason that is the engine's, not a
    // policy: `setGroup` on the current group emits CurrentGroupChanged, every context
    // re-resolves its input method, and the engine that was composing is deactivated — which
    // for Pinyin is `reset`. The group and the profile are written by that same call
    // (`setGroup` then `save`), so there is no order in which the list is stored without the
    // switch happening.
    if (const auto holder = composition_holder_on_loop(); holder.busy) {
      error = busy_holder(holder) +
              "Changing the input-method list switches the method a composing context uses, "
              "which ends its composition, and the list is stored by that same official call. "
              "Nothing was written.";
      return SettingsStatus::Busy;
    }
    // The first enabled method is the one in use, so it is also Items/0's content and
    // DefaultIM; the rest follow in the user's order (see group_items_with_off_slot).
    auto group = current_group;
    // A retained entry keeps the fields it had, taken from the user's own entries. The
    // official `layoutFor(name)` cannot be used here: it returns the *first* item with that
    // name, which is the slot when a user method and the slot share one, and the marker
    // would be written onto a real entry.
    const auto current_items = selection::group_enabled_items(group_items(current_group));
    std::vector<selection::GroupItem> methods;
    methods.reserve(plan->methods.size());
    for (const auto &name : plan->methods) {
      const auto kept = std::find_if(current_items.begin(), current_items.end(),
                                     [&](const selection::GroupItem &item) {
                                       return item.name == name;
                                     });
      methods.push_back(kept == current_items.end() ? selection::GroupItem{name, {}}
                                                    : *kept);
    }
    auto items = selection::group_items_with_off_slot(methods, plan->methods.front(), available);
    write_group(group, items, plan->methods.front());
    manager.setGroup(std::move(group));
    manager.save();
    return im_list_on_loop(out, error);
  }

  static std::vector<selection::GroupItem> group_items(const fcitx::InputMethodGroup &group) {
    std::vector<selection::GroupItem> items;
    items.reserve(group.inputMethodList().size());
    for (const auto &item : group.inputMethodList()) {
      items.push_back({item.name(), item.layout()});
    }
    return items;
  }
  static void write_group(fcitx::InputMethodGroup &group,
                          const std::vector<selection::GroupItem> &items,
                          const std::string &default_method) {
    group.inputMethodList().clear();
    for (const auto &item : items) {
      fcitx::InputMethodGroupItem entry(item.name);
      if (!item.layout.empty())
        entry.setLayout(item.layout);
      group.inputMethodList().push_back(std::move(entry));
    }
    group.setDefaultInputMethod(default_method);
  }
  static std::vector<std::string> method_names(const fcitx::InputMethodGroup &group) {
    std::vector<std::string> names;
    names.reserve(group.inputMethodList().size());
    for (const auto &item : group.inputMethodList()) {
      names.push_back(item.name());
    }
    return names;
  }
  // Fcitx owns the profile: with a profile the loaded group is kept verbatim, and
  // only a group that names no input method this runtime defines is replaced. With
  // no profile at all this is a first run, and the first-run default is built
  // explicitly (Pinyin default) instead of accepting Fcitx's built-in fallback,
  // which depends on load order and layout availability.
  //
  // Whatever the source, the group is then given the shape Fcitx's switch needs:
  // Items/0 carries the method in use as well (see group_items_with_off_slot), so
  // the group has the second entry `canTrigger()` requires and `DefaultIM` names the
  // method in use instead of being rewritten to Items/1. The method in use is the
  // one the group resolved to before this change — Items/0 — so a saved list and
  // its scheme are preserved exactly, and Items/1.. are the user's list unchanged.
  static void ensure_usable_group(fcitx::Instance &instance) {
    auto &manager = instance.inputMethodManager();
    std::vector<std::string> available;
    for (const char *name : {"pinyin", "shuangpin"}) {
      if (manager.entry(name)) {
        available.emplace_back(name);
      }
    }
    const bool profile_present = !fcitx::StandardPaths::global()
                                      .locate(fcitx::StandardPathsType::PkgConfig, "profile")
                                      .empty();
    auto group = manager.currentGroup();
    const auto plan = selection::plan_startup_group(
        profile_present, group.defaultInputMethod(), method_names(group), available);
    const auto normalization =
        selection::normalize_group(group_items(group), group.defaultInputMethod(), plan.replace,
                                   plan.methods, plan.default_method, available);
    if (!normalization.rewrite) {
      // Already this feature's shape (or nothing to normalize): the user's methods and the
      // method in use are what was written last time, so nothing is touched and the profile
      // is not rewritten on every start.
      log_group(instance, profile_present, false);
      return;
    }
    write_group(group, normalization.items, normalization.default_method);
    manager.setGroup(std::move(group));
    log_group(instance, profile_present, plan.replace);
  }
  // Development observable for the WP3 verification: which input method a bound
  // context will start in, and where the group came from. Selection itself stays
  // Fcitx's (the profile); this line never decides anything.
  static void log_group(const fcitx::Instance &instance, bool profile_present, bool replaced) {
    const auto &group = instance.inputMethodManager().currentGroup();
    std::string methods;
    for (const auto &item : group.inputMethodList()) {
      methods += (methods.empty() ? "" : ",") + item.name();
    }
    const auto current =
        group.inputMethodList().empty() ? std::string() : group.inputMethodList().front().name();
    std::fprintf(
        stderr,
        "[FusionHost] input method group: [%s] current=%s default=%s profile=%s source=%s\n",
        methods.c_str(), current.c_str(), group.defaultInputMethod().c_str(),
        profile_present ? "present" : "absent", replaced ? "first-run-default" : "loaded");
  }
  static std::string key_name(const BackendStimulus &stimulus) {
    switch (stimulus.type) {
    case BackendStimulus::Type::Character:
      return std::string(1, stimulus.character);
    case BackendStimulus::Type::Space:
      return "space";
    case BackendStimulus::Type::Backspace:
      return "BackSpace";
    case BackendStimulus::Type::Escape:
      return "Escape";
    case BackendStimulus::Type::Return:
      return "Return";
    case BackendStimulus::Type::KeyRelease:
      // A release always carries its keysym, so the name is never used for identity.
      break;
    case BackendStimulus::Type::SelectCandidate:
    case BackendStimulus::Type::PageNext:
    case BackendStimulus::Type::PagePrev:
    case BackendStimulus::Type::CursorPrev:
    case BackendStimulus::Type::CursorNext:
      break; // not a key: apply_candidate_action handled it
    }
    throw std::runtime_error("unsupported backend stimulus");
  }
  InputContext *find(Binding binding) {
    auto found = contexts_.find(binding.context);
    return found != contexts_.end() && found->second->binding == binding ? found->second.get()
                                                                         : nullptr;
  }
  void fence(const char *kind, const char *cause, std::int64_t waited_ms) {
    std::lock_guard lock(fence_mutex_);
    if (healthy_.exchange(false) && !stopping_)
      fence_ = BackendFence{kind, waited_ms, cause};
  }

  template <class Function> bool invoke(const char *kind, Function function) {
    // At most one admitted request, including timed-out work. Contending callers
    // reject immediately: no unbounded application queue or second causal ledger.
    std::unique_lock admission(admission_, std::try_to_lock);
    if (!admission || !healthy())
      return false;
    auto task = std::make_shared<std::packaged_task<bool()>>(std::move(function));
    auto result = task->get_future();
    {
      std::lock_guard dispatch(dispatch_);
      if (!instance_ || !healthy())
        return false;
      instance_->eventDispatcher().schedule([task] { (*task)(); });
    }
    const auto start = std::chrono::steady_clock::now();
    const auto elapsed = [start] {
      return std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now() - start).count();
    };
    if (result.wait_for(request_wait) != std::future_status::ready) {
      fence(kind, "timeout", elapsed());
      return false;
    }
    try {
      return result.get();
    } catch (...) {
      fence(kind, "exception", elapsed());
      return false;
    }
  }
  void run() noexcept {
    bool startup_sent = false;
    std::unique_ptr<fcitx::Instance> runtime;
    try {
      // Normal Windows built-in resource resolution must use the backend runtime
      // DLL location, never Notepad.exe's installation directory.
      std::call_once(paths_initialized, [user_path = options_.user_path] {
        fcitx::mainInstanceHandle = GetModuleHandleW(L"Fcitx5Utils.dll");
        // U1: the product Host persists through Fcitx's own per-user paths. A test
        // or fixture keeps the skipped path so it never reads or writes them.
        if (!user_path)
          fcitx::setEnvironment("SKIP_FCITX_USER_PATH", "1");
        fcitx::setEnvironment("SKIP_FCITX_SYSTEM_PATH", "1");
      });
      char program[] = "fusion-host", disable[] = "--disable=all";
      std::string enable = "--enable=pinyin,punctuation,pinyinhelper,quickphrase,spell,clipboard";
      if (traditional_.start())
        enable += ",chttrans";
      char *argv[] = {program, disable, enable.data()};
      runtime = std::make_unique<fcitx::Instance>(3, argv);
      auto &instance = *runtime;
      instance.addonManager().registerDefaultLoader(&registry());
      {
        std::lock_guard dispatch(dispatch_);
        instance_ = &instance;
      }
      instance.eventDispatcher().schedule([this, &instance, &startup_sent] {
        if (stopping_.load()) {
          if (!startup_sent) {
            try {
              startup_.set_value(false);
            } catch (...) {
            }
          }
          instance.exit();
          return;
        }
        if (stopping_.load()) {
          if (!startup_sent) {
            try {
              startup_.set_value(false);
            } catch (...) {
            }
          }
          instance.exit();
          return;
        }
        const bool available = instance.addonManager().addon("pinyin", true) != nullptr;
        if (available) {
          // The Host's one stored presentation value, read from Fcitx's per-user
          // configuration directory before the first page can be projected. A missing file
          // reads as the schema default (vertical), which is exactly the presentation this
          // product shipped before the option existed, so an upgrade changes nothing for a
          // user who never opens the setting.
          visits_.policy.start(instance);
          fcitx::readAsIni(presentation_config_, candidate_presentation_config_path);
          candidate_preference_.store(fixture_preference(options_.fixture_candidate_layout,
                                                          presentation_config_.layout.value()));
          candidate_font_.store(candidate_font_for(presentation_config_));
          ensure_usable_group(instance);
          if (!options_.fixture_input_methods.empty()) {
            // Fixture-only: apply a saved profile's list through the same
            // normalization the product uses at startup, so a test can measure e.g. a
            // single-Shuangpin list without touching the user's profile.
            auto group = instance.inputMethodManager().currentGroup();
            std::vector<std::string> names;
            std::vector<std::string> fixture_available;
            for (const auto *name : {"pinyin", "shuangpin"}) {
              if (instance.inputMethodManager().entry(name))
                fixture_available.emplace_back(name);
            }
            for (const auto &name : options_.fixture_input_methods) {
              if (instance.inputMethodManager().entry(name))
                names.emplace_back(name);
            }
            const auto active = options_.fixture_default_method.empty() || names.empty()
                                    ? (names.empty() ? std::string() : names.front())
                                    : options_.fixture_default_method;
            write_group(group,
                        selection::group_items_with_off_slot(
                            selection::items_from_names(names), active, fixture_available),
                        active);
            instance.inputMethodManager().setGroup(std::move(group));
            log_group(instance, true, false);
          }
          if (!options_.fixture_global_hotkey.empty() || !options_.fixture_alt_trigger_key.empty()) {
            // Fixture-only global keys. Fcitx exposes no setter for its global hotkeys, and
            // their configuration layer is only reachable through this instance, so the
            // values are loaded the same way the product loads its presentation option. The
            // partial load leaves every other hotkey at its own value.
            // A Fcitx key list is stored as indexed children of the option node, and the
            // list unmarshaller clears the value first: writing a scalar here would leave
            // the list empty instead of replacing it.
            fcitx::RawConfig hotkeys;
            if (!options_.fixture_global_hotkey.empty()) {
              hotkeys["Hotkey"]["TriggerKeys"]["0"] = options_.fixture_global_hotkey;
            }
            // The modifier-only "temporarily switch input method" key: the product reads
            // this from the user's own configuration and never overrides it, so a test
            // that wants a different key rebinds it through the same partial load.
            if (!options_.fixture_alt_trigger_key.empty()) {
              hotkeys["Hotkey"]["AltTriggerKeys"]["0"] = options_.fixture_alt_trigger_key;
            }
            instance.globalConfig().load(hotkeys, true);
          }
          // Development observable for the WP3 verification: where Fcitx resolves its
          // per-user directories (U1 storage). The group line is printed by
          // ensure_usable_group together with where the group came from.
          const auto &paths = fcitx::StandardPaths::global();
          std::fprintf(stderr, "[FusionHost] fcitx user config: %s\n",
                       paths.userDirectory(fcitx::StandardPathsType::Config).string().c_str());
          std::fprintf(stderr, "[FusionHost] fcitx user data: %s\n",
                       paths.userDirectory(fcitx::StandardPathsType::Data).string().c_str());
        }
        healthy_ = available;
        startup_.set_value(available);
        startup_sent = true;
        if (!available)
          instance.exit(1);
      });
      instance.exec();
      fence("loop_exit", "loop_exit", 0);
      for (auto &[id, context] : contexts_) {
        (void)id;
        context->lifecycle = true;
      }
      contexts_.clear();
      std::lock_guard dispatch(dispatch_);
      instance_ = nullptr;
      if (!startup_sent) {
        try {
          startup_.set_value(false);
        } catch (...) {
        }
      }
      if (!startup_sent) {
        try {
          startup_.set_value(false);
        } catch (...) {
        }
      }
    } catch (...) {
      fence("loop_exit", "loop_exit", 0);
      std::lock_guard dispatch(dispatch_);
      instance_ = nullptr;
      for (auto &[id, context] : contexts_) {
        (void)id;
        context->lifecycle = true;
      }
      contexts_.clear();
      if (!startup_sent) {
        try {
          startup_.set_value(false);
        } catch (...) {
        }
      }
    }
  }
  void shutdown() {
    stopping_ = true;
    std::lock_guard admission(admission_);
    {
      std::lock_guard dispatch(dispatch_);
      if (instance_)
        instance_->eventDispatcher().schedule([this] {
          for (auto &[id, context] : contexts_) {
            (void)id;
            context->lifecycle = true;
          }
          contexts_.clear();
          instance_->exit();
        });
    }
    if (thread_.joinable())
      thread_.join();
  }
  std::uint64_t session_;
  const FcitxBackendOptions options_;
  mutable std::mutex fence_mutex_;
  std::optional<BackendFence> fence_;
  std::atomic<bool> healthy_{false};
  std::atomic<bool> stopping_{false};
  std::atomic<bool> settings_pending_{false};
  std::mutex admission_, dispatch_;
  std::promise<bool> startup_;
  std::thread thread_;
  fcitx::Instance *instance_ = nullptr; // dispatch_ protects publication; worker owns it
  std::map<std::uint64_t, std::unique_ptr<InputContext>> contexts_;
  // R51: the process id of the client that bound each live context, reported by the Host's
  // pipe. Used only to name the holder of a busy input in the refusal that waits for it; it
  // decides nothing, and a context bound without a pipe transport is simply absent here.
  // R52 adds the id that client used, which is the one its own log names the same context by.
  struct ContextOwner {
    std::uint64_t client_context = 0;
    std::uint32_t pid = 0;
  };
  std::map<std::uint64_t, ContextOwner> owners_;
  // R52: the engine-state changes the contexts observed, waiting for the Host server to name the
  // client context they belong to. Queued rather than logged here because the Fcitx runtime lives
  // in its own module and the Host's diagnostic log is written by the Host server.
  EngineStateQueue engine_states_;
  // The Windows candidate-presentation configuration is the Host's single authoritative
  // store for presentation, read from Fcitx's per-user directory at startup and written
  // only through the settings path below. candidate_preference_ mirrors its layout value
  // for the projection, so no code reads the file or the schema on a keystroke.
  CandidatePresentationConfig presentation_config_;
  entry::Visits visits_;
  traditional::Output traditional_;
  // The stored preference itself, not a derived layout: AutoScroll and Horizontal both
  // resolve to a horizontal row, and the difference between them is the arrangement, so
  // keeping the preference is what stops the two from being confused after a load.
  std::atomic<CandidateLayoutPreference> candidate_preference_{
      CandidateLayoutPreference::Vertical};
  std::atomic<std::shared_ptr<const CandidateFont>> candidate_font_{
      std::make_shared<const CandidateFont>(CandidateFont{"Microsoft YaHei UI", 11})};
};
} // namespace
std::unique_ptr<Backend> make_fcitx_backend(FcitxBackendOptions options) {
  return std::make_unique<FcitxBackend>(options);
}
} // namespace fusion
