#pragma once

#include <windows.h>
#include <cwchar>

namespace fusion::tray {

struct TrayText {
  const wchar_t *running_format;
  const wchar_t *running;
  const wchar_t *absent;
  const wchar_t *checking;
  const wchar_t *settings;
  const wchar_t *traditional;
  const wchar_t *recent;
  const wchar_t *chinese;
  const wchar_t *english;
  const wchar_t *unlisted;
  const wchar_t *restart;
  const wchar_t *logs;
  const wchar_t *exit;
  const wchar_t *balloon_title;
  const wchar_t *balloon_format;
  const wchar_t *error_title;
  const wchar_t *no_directory;
  const wchar_t *launch_failed;

  // Write the PID status and the balloon into their shell buffers, including NUL.
  int format_running(wchar_t (&tip)[128], unsigned long pid) const {
    return swprintf_s(tip, running_format, pid);
  }

  int format_balloon(wchar_t (&info)[256]) const {
    return swprintf_s(info, balloon_format, restart);
  }
};

// Map the user's display LANGID to static tray copy. All Chinese sublanguages
// share one set. Every other value (including zero) defaults to English.
inline const TrayText &tray_text(LANGID language) {
  static constexpr TrayText chinese{
      L"Fusion 输入法：运行中（进程 %lu）",
      L"Fusion 输入法：运行中",
      L"Fusion 输入法：未运行",
      L"Fusion 输入法：正在检查",
      L"设置",
      L"输出繁体中文", L"最近使用的应用", L"中文", L"英文", L"不单独设置",
      L"重启输入法后台",
      L"打开日志文件夹",
      L"退出托盘图标",
      L"输入法后台已停止",
      L"现在无法使用 Fusion 输入法。请右键点击这个图标，选择“%ls”。",
      L"Fusion 设置",
      L"无法确定 Fusion 安装版本目录。",
      L"无法启动 Fusion 设置。请确认当前安装包包含 bin\\settings\\FusionSettings.exe，"
      L"且 FusionHost 正在运行。"};
  static constexpr TrayText english{
      L"Fusion: Host running (pid %lu)",
      L"Fusion: Host running",
      L"Fusion: Host not running",
      L"Fusion: checking the Host",
      L"Settings",
      L"Traditional Chinese output", L"Most recent application", L"Chinese", L"English", L"No separate setting",
      L"Restart FusionHost",
      L"Open log folder",
      L"Exit Fusion tray",
      L"Fusion Host stopped",
      L"The Fusion Host is not running, so the input method is unavailable. Use "
      L"\"%ls\" in this menu to start it again.",
      L"Fusion Settings",
      L"Could not determine the Fusion installation directory.",
      L"Could not start Fusion Settings. Check that this package contains "
      L"bin\\settings\\FusionSettings.exe and that FusionHost is running."};
  return PRIMARYLANGID(language) == LANG_CHINESE ? chinese : english;
}

} // namespace fusion::tray
