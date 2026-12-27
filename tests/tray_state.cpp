// Watch detects exits. Only Recovery may request a cap balloon.

#include "tray/application_menu.hpp"
#include "tray/tray_state.hpp"
#include "tray/tray_text.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

namespace {

int failures = 0;

void expect(bool condition, const char *what) {
  if (!condition) {
    std::printf("FAIL %s\n", what);
    ++failures;
  }
}

void check_applications() {
  using namespace fusion;
  using namespace fusion::tray;
  using Value = SettingsValue;
  auto output = Value::object();
  output.entries["Enabled"] = Value::string("False");
  output.entries["Profile"] = Value::string("2");
  output.entries["Problem"] = Value::string("");
  auto toggle = traditional_toggle(output);
  expect(toggle && toggle->entries.at("Expected") == output &&
             toggle->entries.at("Next").entries.at("Profile").scalar == "2" &&
             toggle->entries.at("Next").entries.at("Enabled").scalar == "True",
         "traditional switch preserves standard and checks displayed state");
  output.entries["Problem"] = Value::string("unavailable");
  expect(!traditional_toggle(output), "unavailable conversion is not offered");
  SettingsSnapshot config;
  Value recent = Value::object();
  auto &fields = config.values.entries;
  fields["Enabled"] = Value::string("True");
  fields["FirstOnly"] = Value::string("False");
  auto &rows = fields["Rules"] = Value::object();
  rows.entries["Other.exe"] = Value::string("English");
  SettingsOptionDescription rules;
  rules.name = "Rules";
  auto &builtins = rules.properties.entries["BuiltIn"] = Value::object();
  builtins.entries["Sample.exe"] = Value::string("Chinese");
  config.types.push_back({"Applications", {rules}});
  expect(!ApplicationMenu::read(1, config, recent).available(), "no recent name");
  recent.entries["0"] = Value::string("sample.EXE");
  expect(!ApplicationMenu::read(0, config, recent).available(), "no Host");
  fields["Enabled"] = Value::string("False");
  expect(!ApplicationMenu::read(1, config, recent).available(), "feature off");
  fields["Enabled"] = Value::string("True");
  auto menu = ApplicationMenu::read(1, config, recent);
  expect(menu.available() && menu.builtin && menu.checked == Choice::Chinese, "default from Host");
  auto update = menu.change(menu, Choice::Unlisted);
  expect(update && update->entries.at("Expected") == config.values &&
         update->entries.at("Next").entries.at("Rules").entries.at("sample.EXE").scalar == "Disabled",
         "disable built-in with baseline");
  expect(!menu.change(ApplicationMenu::read(2, config, recent), Choice::English), "replacement refused");
  rows.entries["Editor.exe"] = Value::string("English");
  expect(!menu.change(ApplicationMenu::read(1, config, recent), Choice::English), "stale rules");
  recent.entries["0"] = Value::string("editor.exe");
  auto user = ApplicationMenu::read(1, config, recent);
  expect(!menu.change(user, Choice::English), "stale selection");
  expect(!user.builtin && user.checked == Choice::English, "custom override");
  auto removed = user.change(user, Choice::Unlisted);
  expect(removed && removed->entries.at("Next").entries.at("Rules").entries.size() == 1 &&
         removed->entries.at("Next").entries.at("Rules").entries.contains("Other.exe"),
         "remove only this override");
  expect(!user.change(user, Choice::English), "no duplicate write");
}

void check_text() {
  using fusion::tray::tray_text;
  using namespace std::literals;

  const auto &zh = tray_text(0x0804);
  const auto &en = tray_text(0x0409);
  expect(&zh != &en, "Chinese and English are distinct");
  for (int id : {0x0804, 0x0404, 0x0C04, 0x1004, 0x1404})
    expect(&tray_text(static_cast<LANGID>(id)) == &zh, "Chinese display language");
  for (int id : {0x0409, 0x0411, 0x0412, 0})
    expect(&tray_text(static_cast<LANGID>(id)) == &en, "English fallback");

  expect(zh.running_format == L"Fusion 输入法：运行中（进程 %lu）"sv, "zh PID format");
  expect(zh.running == L"Fusion 输入法：运行中"sv, "zh running");
  expect(zh.absent == L"Fusion 输入法：未运行"sv, "zh absent");
  expect(zh.checking == L"Fusion 输入法：正在检查"sv, "zh checking");
  expect(zh.settings == L"设置"sv, "zh settings");
  expect(zh.restart == L"重启输入法后台"sv, "zh restart");
  expect(zh.logs == L"打开日志文件夹"sv, "zh logs");
  expect(zh.exit == L"退出托盘图标"sv, "zh exit");
  expect(zh.balloon_title == L"输入法后台已停止"sv, "zh balloon title");
  expect(zh.error_title == L"Fusion 设置"sv, "zh error title");
  expect(zh.no_directory == L"无法确定 Fusion 安装版本目录。"sv, "zh directory");
  expect(zh.launch_failed == L"无法启动 Fusion 设置。请确认当前安装包包含 "
                             L"bin\\settings\\FusionSettings.exe，且 FusionHost 正在运行。"sv,
         "zh launch");

  expect(en.running_format == L"Fusion: Host running (pid %lu)"sv, "en PID format");
  expect(en.running == L"Fusion: Host running"sv, "en running");
  expect(en.absent == L"Fusion: Host not running"sv, "en absent");
  expect(en.checking == L"Fusion: checking the Host"sv, "en checking");
  expect(en.settings == L"Settings"sv, "en settings");
  expect(en.restart == L"Restart FusionHost"sv, "en restart");
  expect(en.logs == L"Open log folder"sv, "en logs");
  expect(en.exit == L"Exit Fusion tray"sv, "en exit");
  expect(en.balloon_title == L"Fusion Host stopped"sv, "en balloon title");
  expect(en.error_title == L"Fusion Settings"sv, "en error title");
  expect(en.no_directory == L"Could not determine the Fusion installation directory."sv,
         "en directory");
  expect(en.launch_failed == L"Could not start Fusion Settings. Check that this package contains "
                             L"bin\\settings\\FusionSettings.exe and that FusionHost is running."sv,
         "en launch");

  for (const auto *text : {&zh, &en}) {
    for (auto tip : {text->running, text->absent, text->checking})
      expect(wcslen(tip) + 1 <= 128, "tooltip fits");
    expect(wcslen(text->balloon_title) + 1 <= 64, "title fits");
    wchar_t tip[128]{}, info[256]{};
    int n = text->format_running(tip, 4294967295UL);
    expect(n > 0 && n + 1 <= 128, "maximum PID fits");
    expect(tip == (text == &zh ? L"Fusion 输入法：运行中（进程 4294967295）"sv
                               : L"Fusion: Host running (pid 4294967295)"sv), "PID status");
    n = text->format_balloon(info);
    expect(n > 0 && n + 1 <= 256, "balloon fits");
    expect(wcsstr(info, text->restart) != nullptr, "balloon names restart action");
    expect(info == (text == &zh
        ? L"现在无法使用 Fusion 输入法。请右键点击这个图标，选择“重启输入法后台”。"sv
        : L"The Fusion Host is not running, so the input method is unavailable. Use "
          L"\"Restart FusionHost\" in this menu to start it again."sv), "balloon text");
  }
}

void check_main_source() {
  const auto root = std::filesystem::path(__FILE__).parent_path().parent_path();
  std::ifstream file(root / "src/tray/main.cpp");
  const std::string source(std::istreambuf_iterator<char>{file}, {});
  expect(!source.empty(), "read tray source");
  for (auto start : {"Fusion 输入法：", "设置", "重启输入法后台", "打开日志文件夹",
                     "退出托盘图标", "输入法后台已停止", "现在无法使用", "Fusion 设置",
                     "无法确定", "无法启动", "Fusion: ", "Settings\"", "Restart FusionHost",
                     "Open log folder", "Exit Fusion tray", "Fusion Host stopped",
                     "The Fusion Host is not running", "Fusion Settings", "Could not determine",
                     "Could not start"})
    expect(source.find(std::string("L\"") + start) == std::string::npos, start);
}

} // namespace

int main(int argc, char **argv) {
  using namespace fusion::tray;
  if (argc == 2) {
    Recovery r;
    const std::string_view test(argv[1]);
    const bool live = test == "cap_unhealthy";
    auto tick = [&](unsigned long long t, unsigned long pid, bool running, bool suppressed = false) {
      return r.poll(t, pid, running, running && live, suppressed, false);
    };
    if (test == "startup")
      return tick(0, 0, false) != Action::None || tick(Recovery::quiet_ms, 0, false) != Action::None;
    if (test == "busy")
      return r.poll(0, 1, false, false, false, true) != Action::InProgress;
    for (int i = 0; i < 3; ++i)
      expect(tick(i, 42, live) == (live ? Action::Unhealthy : Action::Exited), "silent restart");
    expect(tick(3, 42, live) == Action::CapReached, "one balloon");
    if (test == "manual")
      r.intentional_stop();
    else if (test == "running")
      tick(4, 0, true);
    else if (test != "cap_exit" && !live)
      expect(tick(4, 42, false, true) == Action::Suppressed, "intentional stop");
    expect(tick(Recovery::quiet_ms + 1, 0, live) == Action::None, "cap holds");
    const Action expected = live ? Action::Unhealthy :
        test == "cap_exit" ? Action::Exited : Action::None;
    expect(tick(Recovery::quiet_ms + 2, 0, live) == expected, "quiet interval");
    if (expected == Action::Exited)
      expect(r.exited_pid() == 42, "retained exit identity");
    expect(tick(Recovery::quiet_ms + 3, 0, false) == Action::None, "no duplicate exit");
    return failures;
  }
  check_text();
  check_applications();
  check_main_source();
  using fusion::tray::HostState;
  using fusion::tray::Observation;
  using fusion::tray::Watch;

  {
    Watch watch;
    const Observation step = watch.observe(false, 0, false);
    expect(step.changed, "a first absent observation establishes the baseline");
    expect(!step.exited, "a first absent observation does not notify");
    expect(step.state == HostState::Absent, "a first absent observation is absent");
  }
  {
    Watch watch;
    const Observation step = watch.observe(true, 100, false);
    expect(step.changed, "a first running observation establishes the baseline");
    expect(!step.exited, "a first running observation does not notify");
    expect(!step.identity_changed, "a first running observation is not an identity change");
    expect(step.state == HostState::Running, "a first running observation is running");
  }
  {
    Watch watch;
    (void)watch.observe(true, 100, false);
    const Observation step = watch.observe(false, 0, false);
    expect(step.changed, "running -> absent changes the state");
    expect(step.exited, "running -> absent is eligible for silent restart");
    expect(step.state == HostState::Absent, "running -> absent is absent");
  }
  {
    Watch watch;
    (void)watch.observe(true, 100, false);
    (void)watch.observe(false, 0, false);
    const Observation step = watch.observe(false, 0, false);
    expect(!step.changed, "a repeated absent observation does not change the state");
    expect(!step.exited, "a repeated absent observation does not notify again");
  }
  {
    Watch watch;
    (void)watch.observe(true, 100, false);
    (void)watch.observe(false, 0, false);
    const Observation recovered = watch.observe(true, 200, false);
    expect(recovered.changed, "absent -> running changes the state");
    expect(!recovered.exited, "recovery is silent");
    expect(!recovered.identity_changed, "recovery is a transition, not an identity change");
    const Observation again = watch.observe(false, 0, false);
    expect(again.exited, "a later running -> absent transition is eligible again");
  }
  {
    Watch watch;
    (void)watch.observe(true, 100, false);
    const Observation step = watch.observe(false, 0, true); // manual restart in progress
    expect(step.changed, "a suppressed transition still changes the state");
    expect(!step.exited, "a suppressed transition does not notify");
    expect(step.state == HostState::Absent, "a suppressed transition is absent");
    const Observation after = watch.observe(false, 0, false);
    expect(!after.exited, "the suppressed balloon is dropped, not deferred");
  }
  {
    Watch watch;
    (void)watch.observe(true, 100, false);
    (void)watch.observe(false, 0, true);
    (void)watch.observe(true, 300, false);
    const Observation step = watch.observe(false, 0, false);
    expect(step.exited, "suppression does not disable later transitions");
  }
  {
    // A tray started during a restart has no baseline to lose, so it stays quiet.
    Watch watch;
    const Observation step = watch.observe(false, 0, true);
    expect(!step.exited, "a suppressed first observation does not notify");
    expect(watch.state() == HostState::Absent, "a suppressed first observation is absent");
  }
  {
    // The marker bound: fresh at the boundary, stale one millisecond later, so a
    // marker left behind by a crash cannot silence a later real exit.
    expect(fusion::tray::marker_is_fresh(0), "a marker written now is fresh");
    expect(fusion::tray::marker_is_fresh(fusion::tray::restart_marker_fresh_ms),
           "a marker at the freshness bound is still fresh");
    expect(!fusion::tray::marker_is_fresh(fusion::tray::restart_marker_fresh_ms + 1),
           "a marker past the freshness bound is stale");
  }
  {
    // A replacement Host between two polls: same state, new identity. The tooltip
    // must refresh, and the policy must not invent an absence for it.
    Watch watch;
    (void)watch.observe(true, 100, false);
    const Observation replaced = watch.observe(true, 200, false);
    expect(!replaced.changed, "a new Host pid is not a state change");
    expect(replaced.identity_changed, "a new Host pid refreshes the identity");
    expect(!replaced.exited, "a new Host pid does not fabricate an absence");
    const Observation same = watch.observe(true, 200, false);
    expect(!same.identity_changed, "the same pid is not an identity change");
  }
  {
    // A pid that could not be read (0) is not evidence of a new process.
    Watch watch;
    (void)watch.observe(true, 100, false);
    const Observation step = watch.observe(true, 0, false);
    expect(!step.identity_changed, "an unreadable pid is not an identity change");
  }
  {
    // A cancelled session end: the baseline is dropped, so an exit that happened
    // during the attempt is not replayed as a fresh failure, and the next real
    // exit still notifies.
    Watch watch;
    (void)watch.observe(true, 100, false);
    watch.reset();
    const Observation afterCancel = watch.observe(false, 0, false);
    expect(afterCancel.changed, "a re-baseline after cancellation establishes the state");
    expect(!afterCancel.exited, "a cancelled session end does not replay an exit");
    (void)watch.observe(true, 300, false);
    const Observation real = watch.observe(false, 0, false);
    expect(real.exited, "a real exit after cancellation is eligible");
  }

  if (failures != 0) {
    std::printf("tray_state: %d check(s) failed\n", failures);
    return 1;
  }
  std::puts("tray_state: all transition checks passed");
  return 0;
}
