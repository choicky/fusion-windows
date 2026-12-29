# Fusion 输入法 Windows 版

**中文** | [English](#fusion-input-method-for-windows)

一款基于 [Fcitx5](https://github.com/fcitx/fcitx5) 的 Windows 中文输入法，支持全拼和双拼，重点改进了**中英文混合输入**和**词库管理**。

> **目前是测试版**，可以日常试用，但还没有正式发布。[下载最新版本](https://github.com/choicky/fusion-windows/releases)

本项目由个人维护，不是 Fcitx 的官方项目。安卓版见 [choicky/fcitx5-android](https://github.com/choicky/fcitx5-android)。

## 特色

- **拼音和英文连着打**：不用切换到英文，一整句里可以夹着英文。例如全拼输入 `woxiangmaiiphone`，候选里就有“我想买iPhone”。
- **第三方词库直接用**：在设置里就能下载雾凇、白霜、万象、中文维基等词库，也能直接导入**搜狗词库**（`.scel` 文件），不用自己转换格式或改配置。每个词库都能单独启用、停用或删除，下载的词库还能更新。
- **同音字筛选**：同音字太多时，按一下筛选键，再补一两个码，就能缩小候选范围。有两种方式可选：**墨奇辅助码筛选**（按字形）和**笔画筛选**，也可以关闭。
- **每个软件有自己的默认中英文**：终端一开始就默认英文，其他软件默认中文，可以在设置或托盘菜单里逐个修改。
- **学过的词看得见、改得了**：按汉字或拼音查找输入法学过的词，可以添加、改拼音、批量删除和导出，还能连同设置和短语一起备份、恢复。
- **数据留在自己电脑上**：开源，没有广告，不用注册账号，也没有云端输入。安装和打字都不需要联网，只有自己下载词库或检查更新时才会用到网络。

## 已有功能

| 类别 | 功能 |
|---|---|
| 输入 | 全拼、多种双拼方案、模糊音、按键纠错、联想、单按左 Shift 切换中英文、输出繁体中文（设置或托盘切换） |
| 中英混输 | 英文单词候选、中英混合候选、中英文之间自动加空格（可选） |
| 标点 | 自定义标点映射、数字后的标点保持半角、在部分软件里成对输入括号和引号 |
| 生僻字和选字 | 拆字、笔画（输入 `h` 开头）、从词语中选单字，笔画或墨奇辅助码筛选（可选） |
| 候选窗口 | 竖排、横排和自动卷轴三种布局（自动卷轴平时一行，翻页时展开成多行），字体、字号和每页候选数，鼠标点选，长候选查看全文，跟随系统深色模式和强调色，彩色表情 |
| 词库 | 第三方词库的下载（可暂停、继续）、更新和删除，查看来源与许可证，导入自己的 `.dict`、`.txt` 或搜狗 `.scel` 词库，自动学习，忘记词语，管理学过的词 |
| 短语与符号 | 自定义短语、快捷短语、符号和表情候选 |
| 设置 | 中文设置窗口，常用选项都能直接改，候选窗口上的齿轮按钮可以打开它 |
| 数据 | 把设置、学过的词和短语备份成一个 ZIP 文件，并从中恢复。备份文件没有加密 |
| 运行维护 | 单文件安装包、支持 32 位和 64 位应用程序、手动检查更新、任务栏图标显示“双”“拼”“英”、托盘程序、后台意外退出或卡住时自动重启 |

## 接下来

- **每个软件更多自己的默认设置**：例如标点和输入方式。

顺序和最新进度以[路线图](https://github.com/choicky/fusion-controller/blob/main/docs/ROADMAP.md#current-next)为准。

## 暂不支持

- 32 位 Windows、ARM64，以及除任务栏搜索框以外的沙盒应用（部分应用商店应用）
- 云拼音
- 语音输入
- 把含 Ctrl、Alt 或 Win 的组合键设为输入法快捷键

更多说明见[已知限制](https://github.com/choicky/fusion-controller/blob/main/docs/windows-daily-use.md#7-known-limitations-at-this-scope)。

## 安装

需要 64 位 Windows，目前主要在 Windows 11 上测试。

1. 从[发布页](https://github.com/choicky/fusion-windows/releases)下载 `fusion-windows-<版本>-setup.exe` 并运行。安装包**没有数字签名**，Windows 会提示发布者未知。发布说明里有 SHA-256，可以用来核对文件。
2. 安装或升级后，**注销并重新登录 Windows**，或重启电脑。
3. 按 `Win + 空格`，在“中文（简体）”下选择“Fusion 输入法”。0.4.2 及更早版本显示为 “Fusion Stage 3B (Real Fcitx5 Backend PoC)”。

卸载时可以选择保留或删除个人数据。安装、设置和排查问题见[使用指南](https://github.com/choicky/fusion-controller/blob/main/docs/windows-daily-use.md)（英文为主）。

## 底层基于什么，新做了什么

| 部分 | 来源 |
|---|---|
| 输入法框架 | [Fcitx5](https://github.com/fcitx/fcitx5) |
| 拼音引擎和整句转换 | [LibIME](https://github.com/fcitx/libime)，未修改 |
| 拼音、双拼、标点和快捷短语 | [fcitx5-chinese-addons](https://github.com/fcitx/fcitx5-chinese-addons)，使用本项目的[分支](https://github.com/choicky/fcitx5-chinese-addons) |
| 中英混输、墨奇辅助码筛选 | **本项目新增**，在上述分支中开发，与安卓版共用 |
| 第三方词库目录 | **本项目整理**，由 [fusion-dictionaries](https://github.com/choicky/fusion-dictionaries) 转换和发布，与安卓版共用；词库内容来自各上游项目 |
| Windows 输入接口（TSF）、候选窗口、后台服务 | **本项目新开发**，C++20 |
| 设置程序（含词库管理） | **本项目新开发**，C# 和 WinUI 3 |
| 托盘、安装包、自动恢复 | **本项目新开发** |
| 墨奇码表 | [gaboolic/moqima-tables](https://github.com/gaboolic/moqima-tables) |
| 英文词表 | 整理自[雾凇拼音](https://github.com/iDvel/rime-ice)和[白霜拼音](https://github.com/gaboolic/rime-frost)，另加自选词 |

输入引擎运行在独立的后台进程 `FusionHost.exe` 中，应用程序里只加载一个小型组件，两者在本机通信。这样引擎出错时，不会直接拖垮你正在用的程序。

## 反馈问题

请到 [Issues](https://github.com/choicky/fusion-windows/issues) 反馈，写明 Fusion 版本、Windows 版本、所用程序和操作步骤。**不要上传 `.dmp` 文件**，里面可能有你输入过的文字。

## 开发

- [开发说明](docs/development.md)：代码结构、构建、测试和打包
- [Windows 架构](https://github.com/choicky/fusion-controller/blob/main/docs/windows-architecture.md)和[决策记录](https://github.com/choicky/fusion-controller/blob/main/docs/DECISIONS.md)
- [AGENTS.md](AGENTS.md)：本仓库的开发规则

## 许可证

本仓库自有代码采用 **[LGPL-2.1 或更高版本](LICENSE)**（`LGPL-2.1-or-later`），与 Fcitx5 和 LibIME 一致。你可以使用、修改和再发布；发布修改过的版本时，须按同一许可证提供这部分源代码。Fcitx5、LibIME、fcitx5-chinese-addons、词表、Windows App SDK 和其他第三方组件各自沿用原有许可证，见[组件声明](third_party/runtime-distribution/NOTICES.txt)。

---

# Fusion Input Method for Windows

[中文](#fusion-输入法-windows-版) | **English**

A Chinese input method for Windows built on [Fcitx5](https://github.com/fcitx/fcitx5). It supports full Pinyin and Shuangpin, with a focus on **mixed Chinese–English typing** and **dictionary management**.

> **This is a test version.** It is usable day to day but has not had a formal release. [Download the latest version](https://github.com/choicky/fusion-windows/releases)

This is a personal project and is not affiliated with the Fcitx project. For Android, see [choicky/fcitx5-android](https://github.com/choicky/fcitx5-android).

## Highlights

- **Pinyin and English in one go.** A sentence can contain English without switching modes. In full Pinyin, `woxiangmaiiphone` offers 我想买iPhone as a candidate.
- **Third-party dictionaries, ready to use.** Download Rime Ice, Rime Frost, Wanxiang, Chinese Wikipedia and others from the settings app, or import **Sogou dictionaries** (`.scel` files) directly, without converting files or editing configuration. Each one can be enabled, disabled or removed separately, and downloaded ones can be updated.
- **Filtering characters that sound the same.** When many characters share a reading, press the filter key and add a code letter or two to narrow the list. Choose **MoQi auxiliary codes** (by character shape) or **strokes**, or turn it off.
- **Default language per application.** Terminals start in English from the beginning and other applications in Chinese. Change each one in Settings or the tray menu.
- **Learned words you can see and edit.** Search them by characters or pinyin, add words, correct readings, delete several and export the list. Back them up and restore them together with settings and phrases.
- **Your data stays on your PC.** Open source, with no ads, account or cloud input. Installation and typing need no network connection. Only downloading a dictionary or checking for updates yourself does.

## Available now

| Area | Features |
|---|---|
| Typing | Full Pinyin, several Shuangpin schemes, fuzzy Pinyin, typo correction, prediction, left Shift to switch between Chinese and English, Traditional Chinese output from Settings or the tray |
| Mixed input | English word candidates, mixed Chinese–English candidates, optional automatic spacing |
| Punctuation | Custom punctuation mapping, half-width punctuation after numbers, paired brackets and quotation marks in some applications |
| Rare characters and selection | Input by character parts or by strokes (starting with `h`), picking one character from a word, optional stroke or MoQi auxiliary-code filtering |
| Candidate window | Vertical, horizontal and auto-scroll layouts (auto-scroll starts as one row and expands when you page), font, size and candidates per page, mouse selection, full text for long candidates, system dark mode and accent colour, colour emoji |
| Dictionaries | Download (with pause and resume), update and remove third-party dictionaries, view their sources and licences, import your own `.dict`, `.txt` or Sogou `.scel` files, learning, forget a word, manage learned words |
| Phrases and symbols | Custom phrases, quick phrases, symbol and emoji candidates |
| Settings | A settings app in Chinese for the common options, also opened by the gear button on the candidate window |
| Data | Back up settings, learned words and phrases to one ZIP file and restore them. The file is not encrypted |
| Maintenance | Single-file installer, support for 32-bit and 64-bit applications, manual update check, a taskbar icon that shows 双 (Shuangpin), 拼 (Pinyin) or 英 (English), tray app, automatic restart when the background process exits unexpectedly or hangs |

## Next

- **More defaults per application.** For example punctuation and input method.

The [roadmap](https://github.com/choicky/fusion-controller/blob/main/docs/ROADMAP.md#current-next) has the order and latest status.

## Not supported yet

- 32-bit Windows, ARM64, and sandboxed apps (some Microsoft Store apps) other than the taskbar search box
- Cloud Pinyin
- Voice input
- Input method shortcuts that include Ctrl, Alt or Win

See [known limitations](https://github.com/choicky/fusion-controller/blob/main/docs/windows-daily-use.md#7-known-limitations-at-this-scope) for details.

## Install

Requires 64-bit Windows. Testing is mainly on Windows 11.

1. Download `fusion-windows-<version>-setup.exe` from [Releases](https://github.com/choicky/fusion-windows/releases) and run it. The installer is **not signed**, so Windows reports an unknown publisher. The release notes list its SHA-256 so that you can check the file.
2. After installing or upgrading, **sign out of Windows and back in**, or restart.
3. Press `Win + Space` and choose "Fusion 输入法" under Chinese (Simplified). Versions up to 0.4.2 appear as "Fusion Stage 3B (Real Fcitx5 Backend PoC)".

You can keep or delete your personal data when uninstalling. The [user guide](https://github.com/choicky/fusion-controller/blob/main/docs/windows-daily-use.md) covers installation, settings and troubleshooting.

## What it builds on and what is new

| Part | Origin |
|---|---|
| Input method framework | [Fcitx5](https://github.com/fcitx/fcitx5) |
| Pinyin engine and sentence conversion | [LibIME](https://github.com/fcitx/libime), unmodified |
| Pinyin, Shuangpin, punctuation and quick phrases | [fcitx5-chinese-addons](https://github.com/fcitx/fcitx5-chinese-addons), through this project's [fork](https://github.com/choicky/fcitx5-chinese-addons) |
| Mixed Chinese–English input and MoQi auxiliary-code filtering | **Added by this project** in that fork and shared with Android |
| Third-party dictionary catalogue | **Curated by this project**, converted and published in [fusion-dictionaries](https://github.com/choicky/fusion-dictionaries) and shared with Android. The words come from the upstream projects |
| Windows text input (TSF) component, candidate window and background service | **New in this project**, C++20 |
| Settings app, including dictionary management | **New in this project**, C# and WinUI 3 |
| Tray app, installer and automatic recovery | **New in this project** |
| MoQi code table | [gaboolic/moqima-tables](https://github.com/gaboolic/moqima-tables) |
| English word list | Derived from [Rime Ice](https://github.com/iDvel/rime-ice) and [Rime Frost](https://github.com/gaboolic/rime-frost), plus words selected by this project |

The engine runs in a separate background process, `FusionHost.exe`. Applications load only a small component that talks to it on the same PC, so an engine failure does not directly take down the application you are using.

## Report a problem

Open an [issue](https://github.com/choicky/fusion-windows/issues) with the Fusion version, Windows version, application and steps. **Do not upload `.dmp` files.** They can contain text you typed.

## Development

- [Development notes](docs/development.md): code structure, building, testing and packaging
- [Windows architecture](https://github.com/choicky/fusion-controller/blob/main/docs/windows-architecture.md) and [decision log](https://github.com/choicky/fusion-controller/blob/main/docs/DECISIONS.md)
- [AGENTS.md](AGENTS.md): development rules for this repository

## Licence

The code owned by this repository is licensed under the **[GNU LGPL, version 2.1 or later](LICENSE)** (`LGPL-2.1-or-later`), like Fcitx5 and LibIME. You may use, change and redistribute it. If you distribute a modified version, provide the source of this part under the same licence. Fcitx5, LibIME, fcitx5-chinese-addons, the word lists, the Windows App SDK and other third-party components keep their own licences. See the [component notices](third_party/runtime-distribution/NOTICES.txt).
