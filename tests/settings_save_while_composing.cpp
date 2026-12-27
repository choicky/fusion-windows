// Saving settings while the user is still typing.
//
// Three product promises are measured here, all against the real pinned engine and the real
// Fcitx configuration files:
//
//   1. A page whose value only reaches the *next* projected page — the candidate layout and
//      the global configuration — is saved while a composition is live, and the composition
//      survives untouched. The two pages whose official apply step ends a composition (the
//      Pinyin/Shuangpin configuration, the input-method list) are refused with that reason
//      instead of being applied and losing the user's buffer.
//   2. A save the filesystem refuses leaves the stored file, what GetConfig reports and the
//      live configuration in agreement, so the identical retry really writes.
//   3. The refusal a live preedit causes names the process whose preedit it is, and the reset
//      the TIP runs when a composition ends outside a key is what makes the same save
//      admitted — the wait does not have to be ended by closing the application.
//
// The second is the regression for the global apply path, which used to load the live object
// before writing it: a refused write then left the Host reporting a value it never persisted,
// and the retry matched the "nothing changed" branch and reported success while writing
// nothing. Both assertions of `section_refused_global_write` fail against that order.
//
// The Host's per-user configuration directory is required, because these writes must land in
// real files. The run therefore needs `FUSION_TEST_SETTINGS_PROFILE` naming a throwaway root
// with APPDATA and USERPROFILE redirected into it; without that the process prints SKIP and
// touches nothing. See the guard in main(): it refuses a root that is not a task directory,
// and refuses to run when APPDATA is not inside the root.

#include "fusion/backend.hpp"
#include "fusion/settings_protocol.hpp"
#include "tsf/semantic.hpp"

#include <crtdbg.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

using namespace fusion;

namespace {

void require(bool ok, const char *message) {
  if (!ok)
    throw std::runtime_error(message);
}

std::string lower(std::string value) {
  for (char &ch : value)
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return value;
}

// The MSVC CRT flags getenv as unsafe; this process only reads its own launcher's variables
// and never writes one back, so the bounded form is used rather than disabling the warning.
std::string env_value(const char *name) {
  char *raw = nullptr;
  std::size_t length = 0;
  if (_dupenv_s(&raw, &length, name) != 0 || raw == nullptr)
    return {};
  std::string value(raw);
  std::free(raw);
  return value;
}

// Reads one scalar out of a value tree. The trees are keyed by option name and a nested
// configuration adds one level, so the leaf is looked for at both depths rather than assumed
// to sit at one of them — the same reading the Host's own size check does.
const SettingsValue *leaf_of(const SettingsValue &value, const std::string &name) {
  if (!value.is_map)
    return nullptr;
  const auto direct = value.entries.find(name);
  if (direct != value.entries.end())
    return &direct->second;
  for (const auto &child : value.entries) {
    if (const auto *nested = leaf_of(child.second, name))
      return nested;
  }
  return nullptr;
}

std::string stored_scalar(const SettingsSnapshot &snapshot, const std::string &name) {
  const SettingsValue *leaf = leaf_of(snapshot.values, name);
  return leaf != nullptr ? leaf->scalar : std::string();
}

// R51: a refusal that waits for a live input states which of the two waits it is, and whose,
// in a machine-readable head ahead of the sentence the Host writes. This fixture binds a
// context without a pipe transport in front of it, so the Host was never told a process id:
// the head is still there, with pid 0 and no name invented for it.
void require_holder_head(const std::string &error, const char *condition) {
  const std::string expected = std::string("holder pid=0 why=") + condition + " | ";
  require(error.rfind(expected, 0) == 0,
          "the Busy reply names which condition it is waiting on, ahead of its sentence");
  require(error.find("exe=") == std::string::npos,
          "a client the pipe never identified is not given a process the Host does not know");
}

SettingsValue value_tree(const std::string &name, const std::string &scalar) {
  SettingsValue submitted = SettingsValue::object();
  submitted.entries[name] = SettingsValue::string(scalar);
  return submitted;
}

SettingsValue nested_value_tree(const std::string &group, const std::string &name,
                                const std::string &scalar) {
  SettingsValue submitted = SettingsValue::object();
  submitted.entries[group] = value_tree(name, scalar);
  return submitted;
}

std::string read_file(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct Driver {
  std::unique_ptr<Backend> backend;
  Binding binding{8301, 1, 1};
  std::uint64_t next = 1;
  CandidatePage page;
  std::int32_t rows = 0;

  explicit Driver(FcitxBackendOptions options) : backend(make_fcitx_backend(std::move(options))) {
    if (!backend->healthy() || !backend->bind(binding))
      throw std::runtime_error("the real backend did not bind");
  }

  BackendBatch send(BackendStimulus stimulus) {
    stimulus.binding = binding;
    stimulus.stimulus_id = next++;
    stimulus.window_rows = rows;
    auto batch = backend->send(stimulus);
    for (const auto &operation : batch.operations)
      if (operation.type == BackendOperation::Type::CandidateSnapshot && operation.page)
        page = *operation.page;
    return batch;
  }
  void type(const std::string &text) {
    for (char ch : text) {
      BackendStimulus stimulus{binding, 0, BackendStimulus::Type::Character, ch};
      stimulus.keysym = static_cast<std::uint8_t>(ch);
      send(stimulus);
    }
  }
  BackendBatch select(std::int32_t index) {
    BackendStimulus stimulus{binding, 0, BackendStimulus::Type::SelectCandidate};
    stimulus.candidate_index = index;
    return send(stimulus);
  }
  static std::string committed(const BackendBatch &batch) {
    std::string text;
    for (const auto &operation : batch.operations)
      if (operation.type == BackendOperation::Type::CommitText)
        text += operation.text;
    return text;
  }
};

// What "the composition survived the save" means, measured rather than assumed: the first
// candidate of the page that was on screen before the save is still the engine's first
// candidate afterwards, and selecting it commits that word. A save that reached the engine
// would have cleared the buffer, so the selection would find no list and commit nothing.
void require_composition_survives(Driver &driver, const char *label) {
  require(!driver.page.entries.empty(), "there is a page to select from");
  const std::string expected = driver.page.entries.front().text;
  const std::string committed = Driver::committed(driver.select(0));
  std::printf("   [%s] the candidate on screen before the save was \"%s\"; the selection "
              "afterwards committed \"%s\"\n",
              label, expected.c_str(), committed.c_str());
  require(!committed.empty(), "the composition was still there after the save");
  require(committed == expected,
          "the word selected after the save is the candidate that was on screen before it");
}

// 1. The candidate layout, saved while a word is still being typed: accepted, stored, and the
//    composition is neither committed nor cleared. The value reaches the next projection,
//    which is the first moment it could be drawn.
void section_presentation_during_composition(Driver &driver) {
  std::printf("[presentation] the layout is saved while a composition is live\n");
  driver.type("nihao");
  require(!driver.page.entries.empty(), "the engine produced no candidates");
  require(driver.page.layout == CandidateLayout::Vertical,
          "the fixture starts from the schema's vertical default");

  SettingsSnapshot snapshot;
  std::string error;
  const auto status = driver.backend->settings_set_config(
      "fcitx://config/candidate-presentation", value_tree("CandidateLayout", "Horizontal"),
      snapshot, error);
  std::printf("   saving the layout with a live composition returned %d%s%s\n",
              static_cast<int>(status), error.empty() ? "" : ": ", error.c_str());
  require(status == SettingsStatus::Ok,
          "a presentation save is not refused because a composition is live");
  require(stored_scalar(snapshot, "CandidateLayout") == "Horizontal",
          "the Host reports the layout it stored");

  require_composition_survives(driver, "presentation");

  driver.type("nihao");
  std::printf("   the next composition was projected as layout=%d arrangement=%d\n",
              static_cast<int>(driver.page.layout), static_cast<int>(driver.page.arrangement));
  require(driver.page.layout == CandidateLayout::Horizontal,
          "the saved layout is what the next projection uses");
}

// 2. The global configuration, saved while a word is still being typed. Its apply step ends
//    with reloadConfig, which re-reads the file and re-derives the state that depends on it
//    without resetting an input context.
void section_global_during_composition(Driver &driver) {
  std::printf("[global] a behavior option is saved while a composition is live\n");
  SettingsSnapshot current;
  std::string error;
  require(driver.backend->settings_get_config("fcitx://config/global", current, error) ==
              SettingsStatus::Ok,
          "the global configuration can be read");
  const std::string name = "ShowInputMethodInformation";
  const std::string before = stored_scalar(current, name);
  require(!before.empty(), "the option this section changes is in the schema");
  const std::string after = lower(before) == "true" ? "False" : "True";

  driver.type("zhongguo");
  require(!driver.page.entries.empty(), "the engine produced no candidates");

  SettingsSnapshot saved;
  const auto status = driver.backend->settings_set_config(
      "fcitx://config/global", nested_value_tree("Behavior", name, after), saved, error);
  std::printf("   saving a global option with a live composition returned %d%s%s\n",
              static_cast<int>(status), error.empty() ? "" : ": ", error.c_str());
  require(status == SettingsStatus::Ok,
          "a global save is not refused because a composition is live");
  require(lower(stored_scalar(saved, name)) == lower(after),
          "the Host reports the value it stored");

  require_composition_survives(driver, "global");

  SettingsSnapshot restored;
  require(driver.backend->settings_set_config("fcitx://config/global",
                                              nested_value_tree("Behavior", name, before),
                                              restored, error) == SettingsStatus::Ok,
          "the option is put back, so the sections below start from the profile's value");
}

// 3. The Pinyin configuration cannot be written without being applied, and its apply step
//    clears every composing context. It is refused with that reason and nothing changes.
void section_engine_page_during_composition(Driver &driver) {
  std::printf("[pinyin] the engine page is refused while a composition is live\n");
  SettingsSnapshot current;
  std::string error;
  require(driver.backend->settings_get_config("fcitx://config/inputmethod/pinyin", current,
                                              error) == SettingsStatus::Ok,
          "the Pinyin configuration can be read");
  const std::string before = stored_scalar(current, "PageSize");
  require(!before.empty(), "the page-size option is in the schema");
  const std::string wanted = before == "9" ? "8" : "9";

  driver.type("nihao");
  require(!driver.page.entries.empty(), "the engine produced no candidates");

  SettingsSnapshot refused;
  const auto status = driver.backend->settings_set_config(
      "fcitx://config/inputmethod/pinyin", value_tree("PageSize", wanted), refused, error);
  std::printf("   saving it with a live composition returned %d\n   reason: %s\n",
              static_cast<int>(status), error.c_str());
  require(status == SettingsStatus::Busy,
          "the engine page is refused while a composition is live, not applied");
  require(error.find("Nothing was written") != std::string::npos,
          "a Busy answer says it wrote nothing, which is what makes a retry safe");
  require_holder_head(error, "preedit");

  SettingsSnapshot after;
  require(driver.backend->settings_get_config("fcitx://config/inputmethod/pinyin", after,
                                              error) == SettingsStatus::Ok,
          "the Pinyin configuration can still be read");
  require(stored_scalar(after, "PageSize") == before,
          "the refused change was not stored, so the same change can really be retried");
  require_composition_survives(driver, "pinyin");

  // The retry the window now performs by itself: the same request, once the buffer is gone.
  SettingsSnapshot applied;
  const auto retried = driver.backend->settings_set_config(
      "fcitx://config/inputmethod/pinyin", value_tree("PageSize", wanted), applied, error);
  require(retried == SettingsStatus::Ok, "the identical request succeeds once nothing is composing");
  require(stored_scalar(applied, "PageSize") == wanted,
          "and the value the user asked for is what the engine now holds");

  // Put the schema value back so the sections below start from the profile's own state.
  SettingsSnapshot restored;
  require(driver.backend->settings_set_config("fcitx://config/inputmethod/pinyin",
                                              value_tree("PageSize", before), restored,
                                              error) == SettingsStatus::Ok,
          "the original value is restored once nothing is composing");
}

// 4. The input-method list is refused for the same class of reason: the group change ends the
//    composition of every context that is composing, and the list is stored by that same call.
void section_im_list_during_composition(Driver &driver) {
  std::printf("[im list] the list is refused while a composition is live\n");
  ImList current;
  std::string error;
  require(driver.backend->settings_get_im_list(current, error) == SettingsStatus::Ok,
          "the input-method list can be read");
  require(current.enabled.size() > 1,
          "this fixture needs both Pinyin and Shuangpin to make a real reorder");

  std::vector<std::string> reordered = current.enabled;
  std::swap(reordered[0], reordered[1]);

  driver.type("nihao");
  require(!driver.page.entries.empty(), "the engine produced no candidates");

  ImList refused;
  const auto status = driver.backend->settings_set_im_list(reordered, refused, error);
  std::printf("   saving the list with a live composition returned %d\n   reason: %s\n",
              static_cast<int>(status), error.c_str());
  require(status == SettingsStatus::Busy, "the list is refused while a composition is live");
  require_holder_head(error, "preedit");

  ImList stored;
  require(driver.backend->settings_get_im_list(stored, error) == SettingsStatus::Ok,
          "the list can still be read");
  require(stored.enabled == current.enabled, "the refused order was not stored");
  require_composition_survives(driver, "im list");

  ImList applied;
  require(driver.backend->settings_set_im_list(reordered, applied, error) == SettingsStatus::Ok,
          "the identical request succeeds once nothing is composing");
  require(applied.enabled == reordered,
          "and the order the user asked for is what the Host now holds");

  ImList restored;
  require(driver.backend->settings_set_im_list(current.enabled, restored, error) ==
              SettingsStatus::Ok,
          "the original order is restored");
}

// 5. A global write the filesystem refuses. The value the Host reports and the file on disk
//    must both stay at the old value, and the identical retry must really write.
void section_refused_global_write(Driver &driver, const std::filesystem::path &config_file) {
  std::printf("[refused write] a global save the filesystem refuses\n");
  require(std::filesystem::exists(config_file),
          "the global configuration file exists before the failure is induced");
  const std::string before = read_file(config_file);
  require(!before.empty(), "and it has content");

  SettingsSnapshot current;
  std::string error;
  require(driver.backend->settings_get_config("fcitx://config/global", current, error) ==
              SettingsStatus::Ok,
          "the global configuration can be read");
  const std::string name = "ShowInputMethodInformation";
  const std::string old_value = stored_scalar(current, name);
  const std::string new_value = lower(old_value) == "true" ? "False" : "True";

  const auto submit = [&](SettingsStatus &status) {
    SettingsSnapshot snapshot;
    status = driver.backend->settings_set_config(
        "fcitx://config/global", nested_value_tree("Behavior", name, new_value), snapshot, error);
  };
  const auto read_back = [&] {
    SettingsSnapshot snapshot;
    std::string readError;
    require(driver.backend->settings_get_config("fcitx://config/global", snapshot, readError) ==
                SettingsStatus::Ok,
            "the global configuration can be read back");
    return stored_scalar(snapshot, name);
  };

  // Fcitx saves by writing a temporary file and renaming it over the target, so holding the
  // target open without delete sharing makes that rename fail. The failure is produced by the
  // real write path, not by a stub.
  HANDLE held = CreateFileW(config_file.wstring().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  require(held != INVALID_HANDLE_VALUE,
          "the configuration file can be held open for the duration of the failure");
  SettingsStatus refused = SettingsStatus::Ok;
  try {
    submit(refused);
  } catch (...) {
    CloseHandle(held);
    throw;
  }
  CloseHandle(held);

  std::printf("   the refused write returned %d%s%s\n", static_cast<int>(refused),
              error.empty() ? "" : ": ", error.c_str());
  require(refused == SettingsStatus::Error,
          "a write the filesystem refuses is reported as a failure");
  require(read_back() == old_value,
          "and GetConfig still reports the stored value, not the one that failed to persist");
  require(read_file(config_file) == before, "the stored file is byte-for-byte unchanged");

  // The retry has to be a real write. Against the load-then-save order it matched the
  // "nothing changed" branch, returned success and wrote nothing.
  SettingsStatus retried = SettingsStatus::Error;
  submit(retried);
  std::printf("   the identical retry returned %d%s%s\n", static_cast<int>(retried),
              error.empty() ? "" : ": ", error.c_str());
  require(retried == SettingsStatus::Ok, "the identical retry succeeds once writing is possible");
  require(lower(read_back()) == lower(new_value), "and the Host reports the new value");
  const std::string after = read_file(config_file);
  require(after != before, "the retry really rewrote the file");

  // And a save with nothing pending still writes nothing.
  SettingsStatus unchanged = SettingsStatus::Error;
  submit(unchanged);
  require(unchanged == SettingsStatus::Ok, "a no-change save reports success");
  require(read_file(config_file) == after, "and touches no file");
}

// 6. R51: the wait that only closing the application used to end.
//
// The owner's run (Firefox, 2026-10-28) had 设置 answer Busy for a Pinyin save and name
// `exe=firefox.exe` as the holder, and went on waiting until Firefox exited: the composition had
// long ended, but the Host context still held the preedit nobody had taken back, because the only
// path that ran the armed reset was a later key. Both halves of what the fix promised are
// measured here against the real engine — that a live preedit really is what holds the save and
// the refusal really names whose it is, and that the reset the TIP now runs when a composition
// ends outside a key really is what makes the identical save admitted and written. Neither the
// gate nor the reset is stubbed: `composition_holder_on_loop` is the question the settings path
// asks, and `Backend::reset` is the call the deferred wake-up makes.
void section_reset_clears_the_wait(Driver &driver) {
  std::printf("[reset] the wait a live preedit causes ends with the reset, not with the app\n");
  // The process the refusal names is the one the Host was told. In the product the pipe reports
  // it; this fixture hands it over directly, so the holder it names is a real process — this one.
  const auto pid = static_cast<std::uint32_t>(GetCurrentProcessId());
  driver.backend->note_context_owner(driver.binding.context, driver.binding.context, pid);

  SettingsSnapshot current;
  std::string error;
  require(driver.backend->settings_get_config("fcitx://config/inputmethod/pinyin", current,
                                              error) == SettingsStatus::Ok,
          "the Pinyin configuration can be read");
  const std::string before = stored_scalar(current, "PageSize");
  require(!before.empty(), "the page-size option is in the schema");
  const std::string wanted = before == "9" ? "8" : "9";

  driver.type("nihao");
  require(!driver.page.entries.empty(), "the engine produced no candidates");

  SettingsSnapshot refused;
  const auto status = driver.backend->settings_set_config(
      "fcitx://config/inputmethod/pinyin", value_tree("PageSize", wanted), refused, error);
  std::printf("   with a live preedit: %d\n   reason: %s\n", static_cast<int>(status),
              error.c_str());
  require(status == SettingsStatus::Busy, "the live preedit, not the candidate list, is the hold");
  require(error.rfind("holder pid=" + std::to_string(pid) + " why=preedit", 0) == 0,
          "the refusal names which condition it waits on and whose process holds it");
  const std::string own_name = "settings_save_while_composing.exe";
  const auto image = error.find(" exe=");
  require(image != std::string::npos &&
              lower(error.substr(image + 5, own_name.size())) == lower(own_name),
          "the holder's image name is the one that belongs to the process the Host was told");
  require(error.find("Pinyin/Shuangpin setting") != std::string::npos &&
              error.find("Nothing was written") != std::string::npos,
          "the refusal still gives the engine's own reason and says it wrote nothing");

  SettingsSnapshot held;
  require(driver.backend->settings_get_config("fcitx://config/inputmethod/pinyin", held, error) ==
              SettingsStatus::Ok,
          "the Pinyin configuration can still be read");
  require(stored_scalar(held, "PageSize") == before, "the refused change was not stored");

  // The R51 flush, exactly as the deferred wake-up runs it: the Host context is put back to the
  // state a fresh input starts from, which is the state the gate above asks about.
  require(driver.backend->reset(driver.binding), "the Host reset the context");
  // The boundary that already flushed and the wake-up that arrives again both end here: a second
  // reset on a clean context is answered, not refused, so an idempotent repeat costs nothing.
  require(driver.backend->reset(driver.binding), "a repeat reset on a clean context costs nothing");

  SettingsSnapshot applied;
  const auto retried = driver.backend->settings_set_config(
      "fcitx://config/inputmethod/pinyin", value_tree("PageSize", wanted), applied, error);
  std::printf("   after the reset: %d%s%s\n", static_cast<int>(retried), error.empty() ? "" : ": ",
              error.c_str());
  require(retried == SettingsStatus::Ok,
          "the identical save is admitted once the preedit the reset cleared is gone");
  require(stored_scalar(applied, "PageSize") == wanted,
          "and the value the user asked for is what the engine now holds");

  SettingsSnapshot restored;
  require(driver.backend->settings_set_config("fcitx://config/inputmethod/pinyin",
                                              value_tree("PageSize", before), restored,
                                              error) == SettingsStatus::Ok,
          "the original value is put back so the profile is left as it was found");
}

// The sections above must all run: a guard that skipped one silently would leave the
// promise it covers unmeasured while the process still exited 0.
constexpr int expected_sections = 6;

// The configuration file the Host's global apply writes, found under the throwaway profile
// rather than assembled from the layout Fcitx happens to use: `config/fcitx5/config` is
// PkgConfig's `config`, which is what `safeSave` replaces. Finding it by walking the profile
// also proves the Host really wrote there.
std::filesystem::path global_config_file(const std::filesystem::path &root) {
  for (const auto &entry : std::filesystem::recursive_directory_iterator(root)) {
    if (!entry.is_regular_file())
      continue;
    const auto path = entry.path();
    if (path.filename() == "config" && path.parent_path().filename() == "fcitx5")
      return path;
  }
  return {};
}

// Every dispatch carries the panel snapshot, even an idle Forward. It must
// be the sole operation and hide the panel, with no document work.
bool idle_forward(const BackendBatch &batch) {
  return batch.disposition == BackendBatch::Disposition::Forward && batch.operations.size() == 1 &&
         batch.operations.front().type == BackendOperation::Type::CandidateSnapshot &&
         batch.operations.front().page && batch.operations.front().page->panel_empty();
}

SettingsValue update(Backend &host, const SettingsValue &next) {
  SettingsSnapshot current;
  std::string error;
  require(host.settings_get_config(ipc::application_uri, current, error) == SettingsStatus::Ok,
          "read policy for conditional save");
  return ipc::application_update(current.values, next);
}

// Only called after the original guarded sections have created both files
// inside the named fixture. No process uses either file between starts.
void check_application_state() {
  std::string error;
  SettingsSnapshot snapshot;
  const char *global = "fcitx://config/global";
  {
    Driver d{FcitxBackendOptions{true}};
    auto &host = *d.backend;
    require(host.settings_get_config(global, snapshot, error) == SettingsStatus::Ok &&
                stored_scalar(snapshot, "ActiveByDefault") == "True", "migration starts Chinese");
    bool found = false;
    for (const auto &type : snapshot.types)
      for (const auto &option : type.options)
        if (option.name == "ActiveByDefault")
          found = option.default_value.scalar == "True";
    require(found, "Restore default is Chinese");
    auto policy = SettingsValue::object();
    policy.entries["Enabled"] = SettingsValue::string("True");
    policy.entries["FirstOnly"] = SettingsValue::string("False");
    policy.entries["Rules"] = value_tree("Settings_Save_While_Composing.EXE", "English");
    require(host.settings_set_config(ipc::application_uri, update(host, policy), snapshot, error) ==
                SettingsStatus::Ok, "save a listed application");
    require(host.settings_set_config(global, nested_value_tree("Behavior", "ShareInputState", "All"),
                                     snapshot, error) == SettingsStatus::Ok, "reload sharing");
    const auto preview = host.preview(GetCurrentProcessId(), {});
    require(preview && !preview->active &&
                preview->mode == static_cast<std::uint8_t>(InputModeCode::Inactive),
            "listed visit before first bind supplies English for display");
    require(host.settings_get_config(ipc::recent_uri, snapshot, error) == SettingsStatus::Ok &&
                snapshot.values.entries.empty(), "visiting alone never records input");
    const Binding unknown = d.binding;
    d.binding.context++;
    host.note_context_owner(d.binding.context, d.binding.context, GetCurrentProcessId());
    require(host.bind(d.binding), "listed window bind");
    auto mode = [&](Binding b) {
      auto state = host.enter(b, {});
      require(state.has_value(), "real entry");
      return state->active;
    };
    // This case checks alternating quote state across an English visit.
    constexpr char punctuation[] = "fcitx://config/addon/punctuation";
    require(host.settings_get_config(punctuation, snapshot, error) == SettingsStatus::Ok,
            "save the shared fixture's pairing preference");
    const auto previous_punctuation = snapshot.values;
    require(host.settings_set_config(punctuation,
                                     value_tree("TypePairedPunctuationsTogether", "False"),
                                     snapshot, error) == SettingsStatus::Ok, "select alternating quotes");
    BackendStimulus quote{d.binding, 0, BackendStimulus::Type::Character, '"'};
    quote.keysym = '"';
    require(Driver::committed(d.send(quote)) == "“", "open quotation before entry");
    host.take_engine_state_changes();
    require(!mode(d.binding), "case-insensitive English entry");
    const auto changes = host.take_engine_state_changes();
    require(changes.size() == 1 && !changes.front().active,
            "R52 sees only the real transition to English");
    require(mode(unknown), "listed application cannot spread English to another window");
    BackendStimulus letter{d.binding, 0, BackendStimulus::Type::Character, 'n'};
    letter.keysym = 'n';
    auto pass = d.send(letter);
    require(idle_forward(pass),
            "first English K must neither compose nor commit");
    require(host.settings_get_config(ipc::recent_uri, snapshot, error) == SettingsStatus::Ok &&
                snapshot.values.entries.size() == 1, "recent application recorded once");
    BackendStimulus shift{d.binding, 0, BackendStimulus::Type::Return};
    shift.keysym = 0xffe1;
    d.send(shift);
    shift.type = BackendStimulus::Type::KeyRelease;
    auto released = d.send(shift);
    require(released.context_was_active && mode(d.binding),
            "manual Shift remains active across repeat focus events");
    require(Driver::committed(d.send(quote)) == "”", "quotation closes across English entry");
    require(host.settings_set_config(punctuation, previous_punctuation, snapshot, error) ==
                SettingsStatus::Ok && snapshot.values == previous_punctuation,
            "restore the shared fixture's pairing preference");
    auto save_rules = [&] {
      require(host.settings_set_config(ipc::application_uri, update(host, policy), snapshot, error) ==
                  SettingsStatus::Ok, "change rules");
    };
    save_rules();
    policy.entries["Rules"].entries["other.exe"] = SettingsValue::string("English");
    save_rules();
    require(mode(d.binding), "unchanged and unrelated rules preserve manual switch");
    const Binding dialog{8303, 1, 1};
    host.note_context_owner(dialog.context, dialog.context, GetCurrentProcessId());
    require(host.bind(dialog) && mode(dialog), "dialog inherits listed state");
    require(d.send(letter).disposition == BackendBatch::Disposition::Consumed,
            "first Chinese key composes");
    policy.entries["Rules"] = value_tree("settings_save_while_composing.exe", "Chinese");
    save_rules();
    policy.entries["Rules"] = value_tree("settings_save_while_composing.exe", "English");
    save_rules();
    auto check_idle = [&] {
      auto key = letter;
      key.binding = dialog;
      key.stimulus_id = d.next++;
      require(idle_forward(host.send(key)), "idle dialog switched without a new entry");
    };
    check_idle();
    const auto pending = host.enter(d.binding, {false, true});
    require(pending && pending->active, "rule change leaves unfinished input in Chinese");
    policy.entries["Enabled"] = SettingsValue::string("False");
    save_rules();
    check_idle();
    policy.entries["Rules"] = SettingsValue::object();
    save_rules();
    check_idle();
    require(host.reset(d.binding), "clear fixture");
    require(host.settings_set_config(global, nested_value_tree("Behavior", "ActiveByDefault", "False"),
                                     snapshot, error) == SettingsStatus::Ok, "explicit English default");
  }
  {
    Driver next{FcitxBackendOptions{true}};
    require(next.backend->settings_get_config(global, snapshot, error) == SettingsStatus::Ok &&
                stored_scalar(snapshot, "ActiveByDefault") == "False", "migration never repeats");
    require(next.backend->settings_get_config(ipc::recent_uri, snapshot, error) == SettingsStatus::Ok &&
                snapshot.values.entries.empty(), "recent applications are session-only");
    BackendStimulus first{next.binding, 0, BackendStimulus::Type::Character, 'n'};
    first.keysym = 'n';
    const auto reply = next.send(first);
    require(idle_forward(reply),
            "never-active English context passes first character");
  }
}

// Run in the guarded writable fixture. Every row starts a new engine so
// the application visit and AltTrigger history cannot leak across rows.
void temporary_switch_matrix() {
  using namespace fusion::tsf;
  enum class Origin { Entry, Default, Shared };
  int cases = 0;
  for (auto origin : {Origin::Entry, Origin::Default, Origin::Shared}) {
    for (int binding = 0; binding < 3; ++binding) {
      for (int delivery = 1; delivery <= 3; ++delivery) {
        ++cases;
        auto host = make_fcitx_backend(FcitxBackendOptions{true});
        SettingsSnapshot snapshot;
        std::string error;
        auto save = [&](const char *uri, const SettingsValue &values) {
          require(host->settings_set_config(uri, values, snapshot, error) == SettingsStatus::Ok,
                  "switch fixture configuration");
        };
        auto global = nested_value_tree("Behavior", "ActiveByDefault",
                                        origin == Origin::Default ? "False" : "True");
        global.entries["Behavior"].entries["ShareInputState"] = SettingsValue::string("All");
        global.entries["Hotkey"] = SettingsValue::object();
        global.entries["Hotkey"].entries["AltTriggerKeys"] = binding == 2
            ? SettingsValue::object() : value_tree("0", binding ? "Shift_R" : "Shift_L");
        save("fcitx://config/global", global);
        auto policy = value_tree("Enabled", origin == Origin::Entry ? "True" : "False");
        policy.entries["FirstOnly"] = SettingsValue::string("False");
        policy.entries["Rules"] = value_tree("settings_save_while_composing.exe", "English");
        save(ipc::application_uri, update(*host, policy));
        auto tap = [&](SemanticController &c, bool right) {
          auto key = translate_key(right ? kVkRShift : kVkLShift, false, false, false);
          require(c.engine_has_work_for(key), "modifier admission");
          auto press = c.begin_key(key, true);
          require(press.frontend.empty(), "no text from press");
          key.release = true;
          require(c.routes_release(key), "modifier release routed");
          auto release = c.release_key(key);
          require(release.frontend.empty() && (!release.page || release.page->panel_empty()),
                  "no text or panel from idle toggle");
        };
        const auto letter = translate_key('N', false, false, false, 'n');
        auto check_letter = [&](SemanticController &c, bool chinese) {
          if (delivery & 1) {
            const bool claim = c.routes_key(letter) && c.engine_has_work_for(letter);
            require(claim == chinese, "first T after temporary switch");
            if (!claim)
              c.application_handled(letter);
          }
          if (delivery & 2) {
            auto answer = c.begin_key(letter, true);
            if (chinese) {
              require(answer.eaten && !answer.forward && !answer.frontend.empty(),
                      "first Chinese K composes");
              for (const auto &work : answer.frontend)
                require(work.operation.type == BackendOperation::Type::SetPreedit &&
                            c.settle_state(work.key, EditResult::AppliedReadback) == Result::Accepted,
                        "only preedit after first Chinese K");
              c.note_composition_terminated();
              require(c.flush_backend_reset(ResetSource::Terminated).ok, "finish fixture preedit");
            } else {
              require(!answer.eaten && answer.forward && answer.frontend.empty() && c.finish_pass(),
                      "first English K stays native");
            }
          }
        };
        host->note_context_owner(51, 51, GetCurrentProcessId());
        SemanticController c(51, 64, *host);
        if (origin == Origin::Shared) {
          require(c.prepare_entry({}, false), "recipient starts active");
          host->note_context_owner(52, 52, GetCurrentProcessId());
          SemanticController source(52, 64, *host);
          require(source.prepare_entry({}, false), "sharing source");
          // Even with no temporary key configured, establish a real shared
          // English state, then remove the temporary key before the visit.
          if (binding == 2) {
            auto with_key = global;
            with_key.entries["Hotkey"].entries["AltTriggerKeys"] = value_tree("0", "Shift_L");
            save("fcitx://config/global", with_key);
          }
          tap(source, binding == 1);
          if (binding == 2)
            save("fcitx://config/global", global);
          source.destroy();
        }
        require(c.prepare_entry({}, delivery != 1), "English entry before first key");
        host->take_engine_state_changes();
        require(c.prepare_entry({}, false) && host->take_engine_state_changes().empty(),
                "no false R52 transition on repeated entry");
        check_letter(c, false);
        for (int step = 0; step < 3; ++step) {
          tap(c, binding == 1 || (binding == 2 && step == 1));
          check_letter(c, binding != 2 && step != 1);
        }
        c.destroy();
      }
    }
  }
  require(cases == 27, "all switch cases executed");
  std::printf("PASS temporary switch: %d cases\n", cases);
}

void application_sections(const std::filesystem::path &root) {
  const auto global = global_config_file(root);
  require(!global.empty(), "isolated global file");
  const auto marker = global.parent_path() / "conf" / "fusion-application-state.conf";
  auto read = [](const auto &path) {
    std::ifstream in(path, std::ios::binary);
    require(in.good(), "isolated file exists");
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  auto write = [](const auto &path, const std::string &content) {
    std::ofstream out(path, std::ios::binary);
    out << content;
    out.close();
    require(out.good(), "write isolated fixture");
  };
  const auto original = read(global), original_policy = read(marker);
  check_application_state();
  temporary_switch_matrix();
  auto start = [&] {
    Driver d{FcitxBackendOptions{true}};
    SettingsSnapshot view;
    std::string error;
    require(d.backend->settings_get_config("fcitx://config/global", view, error) ==
                SettingsStatus::Ok && stored_scalar(view, "ActiveByDefault") == "True",
            "migration always starts Chinese");
    require(d.backend->settings_get_config(ipc::application_uri, view, error) == SettingsStatus::Ok &&
                view.values.entries.at("Rules").entries.size() == 1 &&
                view.values.entries.at("Rules").entries.contains("ok.exe"),
            "ignore only the malformed rule");
  };
  for (int i = 0; i < 5; ++i) {
    write(global, i == 0 ? "[Behavior]\n" : i == 1 ? "[Behavior]\nActiveByDefault=True\n"
                                                    : "[Behavior]\nActiveByDefault=False\n");
    write(marker, "[Rules/0]\nName=bad.exe\nState=invalid\n[Rules/1]\nName=ok.exe\nState=English\n");
    if (i >= 3) {
      const auto &target = i == 3 ? global : marker;
      HANDLE lock = CreateFileW(target.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      require(lock != INVALID_HANDLE_VALUE, "hold migration target");
      try {
        start();
      } catch (...) {
        CloseHandle(lock);
        throw;
      }
      CloseHandle(lock);
      require(read(marker).find("Migrated=True") == std::string::npos, "no premature marker");
    }
    start();
    require(read(global).find("ActiveByDefault=True") != std::string::npos &&
                read(marker).find("Migrated=True") != std::string::npos, "migration durable");
  }
  write(global, original);
  write(marker, original_policy);
  std::puts("PASS migration: 5 cases");
}

std::filesystem::path run() {
  Driver driver{FcitxBackendOptions{/*user_path=*/true}};
  const auto root = std::filesystem::weakly_canonical(env_value("FUSION_TEST_SETTINGS_PROFILE"));

  int sections = 0;

  section_presentation_during_composition(driver);
  ++sections;
  section_global_during_composition(driver);
  ++sections;
  section_engine_page_during_composition(driver);
  ++sections;
  section_im_list_during_composition(driver);
  ++sections;

  // The two global saves above are what created this file, so it is looked for after them:
  // finding it under the throwaway root is also the check that the Host wrote there.
  const auto config_file = global_config_file(root);
  require(!config_file.empty(), "the Host wrote its global configuration inside the profile");
  require(std::filesystem::weakly_canonical(config_file).string().rfind(root.string(), 0) == 0,
          "and the path this check writes is the one inside the named profile root");
  std::printf("   profile file: %s\n",
              std::filesystem::weakly_canonical(config_file).string().c_str());
  section_refused_global_write(driver, config_file);
  ++sections;

  // Last, because it clears the buffer the way the product does rather than by committing, and
  // it is the only section that measures a Host-side reset.
  section_reset_clears_the_wait(driver);
  ++sections;

  require(sections == expected_sections,
          "every section of this check ran; a skipped one would leave its promise unmeasured");
  return root;
}

// The profile this writes into must be the throwaway one. Two independent facts are checked:
// the launcher named the root, and the directory this process actually writes to is inside
// that root. Without both, the process does nothing at all.
bool isolation_holds(std::string &why) {
  const std::string root = env_value("FUSION_TEST_SETTINGS_PROFILE");
  if (root.empty()) {
    why = "FUSION_TEST_SETTINGS_PROFILE is not set";
    return false;
  }
  const std::filesystem::path expected = std::filesystem::weakly_canonical(root);
  const std::string appdata = env_value("APPDATA");
  if (appdata.empty()) {
    why = "APPDATA is not set";
    return false;
  }
  const std::filesystem::path actual = std::filesystem::weakly_canonical(appdata);
  const auto mismatch =
      std::mismatch(expected.begin(), expected.end(), actual.begin(), actual.end());
  if (mismatch.first != expected.end()) {
    why = "APPDATA (" + actual.string() + ") is not inside the named profile root";
    return false;
  }
  return true;
}

} // namespace

int main() {
  _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
  _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);

  std::string why;
  if (!isolation_holds(why)) {
    std::printf("SKIP settings_save_while_composing: %s\n", why.c_str());
    return 0;
  }

  try {
    application_sections(run());
    std::printf("settings_save_while_composing: all sections passed\n");
    return 0;
  } catch (const std::exception &exception) {
    std::printf("FAILED: %s\n", exception.what());
    return 1;
  }
}
