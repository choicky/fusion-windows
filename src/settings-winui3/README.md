# Fusion settings client (C# + WinUI 3)

The Windows settings surface, per D087: a Fusion-owned C# + WinUI 3 client over the
existing Host settings protocol. Official Fcitx configuration semantics, storage and
defaults are unchanged. Live edits use `settings_protocol.hpp`. D097 permits offline replacement
of selected personal files during a confirmed restore.

## Layout

| Path | What it is |
|---|---|
| `FusionSettings.Core/` | Transport, framing, codecs, endpoint naming, connection/handshake, draft/baseline model, key and input-method models, and the workspace that routes edits, splits saves and reconciles uncertain writes |
| `FusionSettings.Core.Tests/` | Focused checks plus real-Host checks over an isolated pipe |
| `FusionSettings.App/` | The WinUI 3 window with nine entries, the key editor, schema-driven rows, application rules under `输入 → 中英文状态`, the zh_CN punctuation editor under `短语与符号`, `备份与恢复`, and manual version checking under `关于` |

`FusionSettings.Core` targets `net10.0` and `net8.0`: the checks run on net10, the app on
net8, which is the runtime it is published against.

`FusionSettings.Core` has **no `PackageReference`** on purpose. That is what lets it build
and test with nothing but a .NET SDK, and it keeps the client's correctness-critical logic
independently verifiable.

**关于 → 检查更新** requests the public GitHub release list only on a click. Published
pre-releases count. The result links to the release page for a newer version. Settings
does not download or install the update. Tests use a fake HTTP handler.

## Personal backup and restore

Save or discard drafts first. Under **备份与恢复**, choose where to save an
unencrypted ZIP or select a local ZIP to preview before replacing either group. The archive contains personal
words and application names. Dictionaries are listed only. A verified catalog match supplies
the version, otherwise the version is unknown. Backup asks the running Host to save and copy learned data on the engine
thread. Settings reads those copies under `%LOCALAPPDATA%\fusion-settings\backups\learned`
and removes them after use. The Host clears leftovers before the next backup. English learning uses the last file
written by the engine, so a previous failed English write can leave recent words out.
A failed backup leaves the previous ZIP intact. Finish typing before a restore because
its orderly stop discards unfinished input.

`FusionSettings.Core/Backup/PersonalFiles.cs` maps the allowed Roaming files. The format-1
`fusion.json` lists their sizes, hashes and dates. Validation runs before stopping the Host.
A restore saves the old groups under `%LOCALAPPDATA%\fusion-settings\backups` (three automatic
ZIPs retained), publishes an undo record, then renames staged files on the data volume.
The automatic copy preserves even damaged bytes so a repair can be undone. Manual backups
still validate file contents. Reopen Settings after an interruption to undo. Only a completed
swap whose restart timed out can also be kept, after a fresh healthy reply. If Settings cannot
verify the Host stopped, leave the files and backup in place until recovery can finish.

Run `dotnet run --project src/settings-winui3/FusionSettings.Core.Tests -- --backup-only`
from the repository root for the synthetic archive, fault injection and recovery checks.
These use a fake lifecycle and temporary folders. Run `FusionSettings.Core.Tests/BackupControl.tests.ps1`
in Windows PowerShell for the worker's mock task, SID and restart checks. The App disables installed backup controls
on a private pipe. For engine validation use a separate writable profile, private endpoint
and matching private stop scope. Never use the installed task or marker for these checks.

Settings writes startup events to `%LOCALAPPDATA%\fusion-settings\trace.log`.
Startup keeps the last run as `trace.previous.log`. A process-local LOCALAPPDATA
override takes precedence over the known folder, as for the dictionary cache.
For exceptions the trace records the type, HResult and stack without the exception
message or source file names. The global XAML handler only records the failure.

## Behaviour the core guarantees

These are the properties the presentation may rely on, each covered by a check:

- **One draft, one value baseline, one schema per view.** `SettingsDraft` holds values only;
  every edit passes the requesting view's snapshot, so the Pinyin view cannot write a field
  only the Shuangpin view describes, and adopting a reply from either view cannot replace the
  other's schema.
- **Only changed options are submitted**, and a no-change save sends no request at all.
  Application rules use the same save bar. API 6 compares the original rules with the
  live policy before replacing it. If the tray changed the policy, the page keeps the
  draft until the user chooses to reload. The Host supplies built-ins, their display names and recent names.
  Browse accepts an `.exe` and fills in only its file name. Cancel or a picker failure
  leaves the field unchanged. A failure is recorded in the private trace.
  The expandable terminal list includes unused defaults without adding editable rules.
  CJK Extension B waits for 保存. Catalog and imported dictionary switches apply immediately.
  In 词库 → 导入词库, select one or more local `.dict`, `.txt` and Sogou `.scel` files.
  Import, restore and application browsing use the Windows App SDK file picker bound to
  the Settings window. They consume local paths directly. Cancel makes no changes.
  For SCEL, Core runs the packaged converter in a private dictionary-cache folder
  (32 MiB source, 64 MiB output, 45 seconds). It discards both console streams.
  A successful conversion uses the original stem for the existing text import and
  reuses the file for a confirmed overwrite. A locked staging folder is retried on
  the next conversion. Unmarked crash leftovers age for an hour, and active conversions
  are protected while waiting for confirmation. The converter can skip individual invalid
  records. Empty output or a dictionary without usable entries cannot replace one.
  If a dictionary operation fails unexpectedly, Settings reports the error and
  releases the busy state. Use 重新加载 to check what the Host actually applied.
  Opening 词库 → 学过的词 requests the first page. Each edit takes effect immediately, including
  each confirmed deletion in a batch. The first failure stops the batch and the page shows
  the confirmed count. Export writes all words as UTF-8 text, one word and its tab-separated
  reading per line. A changed result set interrupts export before replacing the selected file.
  The page InfoBar and the bottom status line share dictionary results, leaving the pending
  count and save confirmation intact. After a refused switch the page rereads the Host list
  and falls back to the last reported state if the list is unavailable.
- **A list is written as an indexed map, empty or not.** The Host reads an empty list back as the
  empty scalar but refuses one on write, so `StringListValue` and `KeyBindingList.ToValue` emit a
  map and an empty map for an empty list. An   empty scalar, an empty list and a list holding an
  empty positional entry stay three different values.
- **成对输入标点** under 短语与符号 → 标点 uses the punctuation addon's
  `TypePairedPunctuationsTogether` through `fcitx://config/addon/punctuation`.
  The addon defaults to on. Its configuration and the map have separate drafts.
  The description explains pass-over and names the supported applications. The Host owns the
  [application rules](../../docs/development.md#paired-punctuation), including focused
  window requirements for WPS Writer and WeCom. Other clients retain single-mark input.
- **The zh_CN punctuation map is Fcitx's own configuration.** The Host serves the official
  `fcitx://config/addon/punctuation/punctuationmap/zh_CN` subconfiguration from the
  punctuation addon; the window only edits the addon's own `Entries` rows through the same
  draft/save bar as every other page. Repeated keys stay repeated, the row index is candidate
  order, `AltMapping` stays on the paired row, and 恢复默认映射 reads the addon's schema
  `DefaultValue` rather than a second table in this client. The table itself lives in the
  workspace, not in the page, so an incomplete row survives leaving the page and coming back,
  and the table Save validates is the one on screen. A save is one call to the addon's checked
  entry point, which builds the complete replacement — rows, lookup map and serialized bytes —
  beside the live profile, validates it, persists it once through Fcitx's own serializer and
  atomic save, and only then publishes it by exchanging containers, so nothing is re-parsed or
  re-allocated after the file is committed: a row the canonical file cannot hold and a write
  that did not complete are reported as two different failures, and both leave the file and the
  live map at the previous table. During that save neither this client nor the Host serializes a row, opens the
  canonical file, or writes a compensating rollback.
- **A write whose outcome is unknown says so.** Once the request frame has started, a lost,
  truncated, late or cancelled reply returns `Indeterminate` with
  `MutationMayHaveBeenApplied` — never "nothing was written". A failure before the frame
  starts is `Unreachable`. Nothing is ever replayed; the caller rereads and reconciles.
- **An uncertain method-list write keeps the request.** The reread becomes the baseline and the
  requested order stays pending unless the reread shows it applied, so "not applied" is never
  reported as saved.
- **A reconnect keeps pending edits, and only pending edits.** A configuration draft keeps its
  pending values. An input-method list the user actually reordered keeps the requested order while
  the baseline moves to the Host's. A list nobody edited adopts the Host's order instead: a cached
  list is not user intent, and keeping it would report a stale order as a local edit and let a
  later save submit a reversal. A retry after a first load that never succeeded creates the drafts
  it does not have, and losing the connection is tracked separately from having loaded, so the
  window offers the retry in both cases.
- **An unparsable key binding is preserved verbatim** (`KeyChord.IsOpaque`) instead of being
  replaced with an empty one, and empty entries keep their positions through a copy or a
  replacement.
- **A refusal says which page it is about, and never reports it as saved.** The save bar
  reports each configuration separately, so one page can say `已保存` while another says `未保存`
  in the same click. Which pages can be refused at all is decided by the Host from what its own
  apply step does, not by the client: the candidate-window and global pages are stored while a
  composition is live, and only the Pinyin/Shuangpin configuration and the input-method list are
  refused, because their official apply step ends the composition that is running. The edit is
  kept in every refusal.
- **The font list is the system's.** 候选字体 is an editable list of the families this session
  has, read from GDI's own enumeration — the same collection the popup draws with — and it never
  rewrites the stored value on open: a family this machine does not have keeps its name and the
  row says Windows will substitute.
- **One click does the waiting.** `Busy` is the one answer the Host gives without having written
  anything, so a save that receives it keeps the edit, says it is not saved yet, and resubmits
  **the pages that answered `Busy`** every 400 ms until the Host is free — serially, off the UI
  thread, and cancellable through 停止等待. Nothing else is retried: a timeout, a lost
  connection, a cancellation, an `Indeterminate` outcome or an `Invalid` rejection ends the save
  exactly as it did before, and that page keeps its edit unsent even while another page waits. A
  page that already succeeded is not sent again either, and a different Host incarnation ends the
  wait rather than receiving an intent formed against another instance.
- **A newer Host is accepted and an older one refused**, per the additive settings-API
  contract; the IPC protocol version is still matched exactly.

## Prerequisites

- **.NET SDK 10.0.402** (current LTS at the time of writing; SDK 10 is supported until
  2028-11-14). Any SDK that supports `net8.0` and `net10.0` works; this is the version the
  build and the checks were verified with.
- **`Microsoft.WindowsAppSDK` 2.5.1** and **`Microsoft.Windows.SDK.BuildTools` 10.0.28000.2705**
  from a NuGet feed. On a machine with normal nuget.org access the project files restore from
  there; in the environment this was built in a mirror was used as transport only, and every
  package was verified against the SHA-512 nuget.org publishes (`fusion-controller` →
  `evidence/settings-winui3-2026-10-21/blocker.md`).

The published app is **self-contained for both .NET and the Windows App SDK**, so it needs
nothing installed on the target machine. That is also why the package is large.

## Build and test

```powershell
# from the repository root
dotnet build src/settings-winui3/FusionSettings.Core.Tests/FusionSettings.Core.Tests.csproj
dotnet run   --project src/settings-winui3/FusionSettings.Core.Tests

# the app, and the folder the package ships
dotnet build   src/settings-winui3/FusionSettings.App/FusionSettings.App.csproj -c Release
dotnet publish src/settings-winui3/FusionSettings.App/FusionSettings.App.csproj -c Release -o <publish-dir>
```

`publish` does not carry the compiled XAML resource index, and the published app then fails
with "Cannot locate resource from ms-appx:///MainWindow.xaml". The project copies
`FusionSettings.pri` across in a post-publish target, so the published folder is complete.

To exercise the unexpected-error path, use a disposable source copy. In the
`ImportAsync` lambda, immediately before constructing the file picker, insert
`await Task.FromException(new InvalidOperationException("private-fixture-path"));`
and publish that copy separately in Release. Run `tools/test/settings-import-failure.ps1`
with `-SettingsExe` pointing to that copy, `-PipeName` set to a private Host's
`fusion-import-test-` name followed by 32 lowercase hex digits, and `-RunRoot`
containing the redirected profile and AppData folders. The test checks the error,
reload, trace redaction and rotation across three launches. Never ship this copy.

Exit code 0 means every check passed, and the count depends on the runtime the Host is built
from, so each figure belongs to the machine and the revision that printed it. Against an enhanced
runtime Host — on the other machine then, and since 2026-10-24 also here — the suite printed **821 checks** for the
round that added the Chinese option labels and **846** for the round that added dictionary
management: **575 of them need no Host** (`--no-integration`), and **271 more run against one**
(the protocol checks, a controlled pipe peer for mutation outcomes and handshake versions, the
workspace path — Global routing, a Shuangpin-only save, clearing the last binding, clearing a string list, the method list,
a failed start and its retry — a scripted peer for an uncertain method-list write, for the three reconnect cases of the
list, and for the cases of a save that meets a busy Host (busy twice then stored with no second click, a saved page not
resubmitted, the wait reported as unsaved and stoppable, an ordinary refusal that ends in one request, a page that failed
another way — `Error`, `Invalid` or `Indeterminate` — while a different page waits and is submitted exactly once, and the
failed half of the shared Pinyin/Shuangpin draft not resubmitted), a
successful global save with its persistence check, a save that stores one page and is refused for another with the refused
edit kept, and read/apply/read-back with incarnation stability). Until 2026-10-24 this workspace's
`runtime-wp3-20261018` was the pre-fork official `61474bd`, which has no 辅助筛选 (`AuxiliaryFilter`):
against that runtime the mixed-option section stopped at that assertion and the same suite printed
**814** with exactly that one check failing — the option was not in the engine there, which is not a
client defect. That 814 is what `b8a81aa` printed on this machine. `tools/fcitx/build-native.ps1` has since
rebuilt the same pinned generation from the sources `cmake/pins.cmake` names — the addon
at `2145c4bf1cff8c62112b9c38db4e6032a190b280` at that round, since moved (the current pin is `98a8cc5`,
which adds the locale-domain fix) for the checked save below — and against that runtime the suite
prints **856 checks with nothing failing** at `e43ccad`; the no-Host half was not run
separately there either, so no split figure is quoted for it, and neither the 821 nor the 846
above covers the Chinese-name chain, which landed after both. The no-Host half also covers the
installed-font list the 候选字体 row offers: the families this session has, once each, sorted, a
name it does not contain reported as missing, and a search that narrows. It also covers the
Chinese presentation of the options this engine added: the labels, the group each row lands in,
one distinct label per stored value, and — the part that is easy to get wrong — that a mapped
enumeration is keyed by the string the Host stores rather than the C++ identifier, compared
against the schema a real Host publishes. The same half covers dictionary management: the
list, an import, the name conflict and its confirmed overwrite, a corrupt file that leaves the
imported dictionary alone, enable/disable, reload and delete — each read back from the Host,
with the learned dictionary compared before and after, and the whole chain again for a Chinese
name, which is the case that travels as UTF-8 and has to come back unchanged. A third
run, pointed at the same profile after the Host has been stopped through its stop event and restarted, printed **13 checks** at that round: the saved global value, the two saved candidate-presentation values, and the punctuation restart chain — the removed
full-width `＃` row survived the new Host process, then the shipped rows were restored from the schema and both `#`
candidates came back. `--no-integration` skips the real-Host section.

On this branch, against the runtime `tools/fcitx/build-native.ps1` builds from the pins in
`cmake/pins.cmake`, the no-Host half prints **610 checks**, the real-Host half
prints **926 checks**, and the restart run prints **5 checks** — nothing failing in any of them.
Those five are the punctuation section alone, because this round's restart set only
`PUNCTUATION_EXPECT=empty`; the global and candidate-presentation restart sections above run only
when their own expectations are set, so that total is not comparable with the 13 recorded there.
The earlier `the engine exposes AuxiliaryFilter` failure was the pre-fork runtime described
above, not this client: the pinned fork exposes the option and the assertion passes unchanged.
`PUNCTUATION_EXPECT=empty` is what the first run prints, and the restart run reads the
deliberately empty table back from the new Host process before restoring the schema defaults.
The native `punctuation_editor` check drives the real engine, forces both halves of a failed
atomic save (a directory that cannot take the temporary file, and a target held without delete
sharing), and reads the live lookup map through the engine's own composition path after each
outcome — the row a refused save carried must not be served, and the row an accepted save carried
must be. The directory half is a denial written into that directory's DACL, so the check requires
the DACL it replaced to be back afterwards, read from the object and compared byte for byte, before
it goes on. It prints `PASS punctuation editor: official subconfig, checked save, one-press #,
paired row, refused rows, failed write, failed replacement, live map, empty table and defaults`
when `FUSION_TEST_PUNCTUATION_PROFILE` contains the directory Fcitx resolves its per-user data to.
That directory is the file the check asserts, so the check asks Fcitx's own `StandardPaths` where
it is instead of deriving it from `APPDATA`: on Windows the roaming folder is resolved from the
user profile, so a throwaway `APPDATA` with the real `USERPROFILE` still makes the engine write
to the product profile. When the resolved directory is outside the profile, the check prints
`SKIP` naming it and touches nothing.

The real window was also driven through UI Automation against an isolated Host: open
`候选与输入 → 更多工具 → 标点映射`, append an empty row, leave the page and come back (the row is
still there), save (refused, file untouched, save bar reports 未保存), complete the row and save
(the canonical file gains exactly that row), then edit a cell and 放弃 (the cell returns to the
stored value and the file is untouched). That run is what found the row-identity defect this
revision also fixes: editing a second column of the same row used to be dropped, because the
record had already been replaced and the control no longer recognised its own row.

### Running the real-Host checks

They need a Host on an isolated endpoint, and they never fall back to the installed
product's pipe. The Host must have a **writable** profile, because the global configuration is
applied through Fcitx's own `safeSave()` and cannot be saved without one: a Host started with
`FUSION_FCITX_SKIP_USER_PATH=1` has no user configuration directory, so the global-save checks
would report the Host's own failure instead of exercising the path.

Point the Host's per-user directories at a throwaway profile. Nothing outside it is read or
written, and the pipe name is refused if it is the production one:

```powershell
$profileRoot = "$env:TEMP\fusion-settings-profile"
New-Item -ItemType Directory -Force "$profileRoot\User\AppData\Roaming","$profileRoot\AppData\Local" | Out-Null
$env:APPDATA = "$profileRoot\User\AppData\Roaming"
$env:LOCALAPPDATA = "$profileRoot\AppData\Local"
$env:USERPROFILE = "$profileRoot\User"
Remove-Item Env:\FUSION_FCITX_SKIP_USER_PATH -ErrorAction SilentlyContinue
Start-Process .\FusionHost.exe -ArgumentList '--pipe-name', '\\.\pipe\fusion-settings-test',
  '--stop-event-scope', 'fusion-settings-test'
```

The Host prints where it resolved its paths; both lines must point inside `$profileRoot`:

```
[FusionHost] fcitx user config: ...\fusion-settings-profile\User\AppData\Roaming\Fcitx5\config
[FusionHost] fcitx user data:   ...\fusion-settings-profile\User\AppData\Roaming\Fcitx5\data
```

The Host build being tested must carry both `data/fcitx5/inputmethod/pinyin.conf` and
`data/fcitx5/inputmethod/shuangpin.conf`. A build tree that has only `pinyin.conf` registers one
input method; the workspace then stops at its first load with
`The requested input-method configuration is unavailable.` before any punctuation check runs.

Then point the checks at the same name (the logical name, without the device path) and at the
profile root, so the no-change save can be checked against the files on disk:

```powershell
$env:FUSION_SETTINGS_TEST_PIPE = "fusion-settings-test"
$env:FUSION_SETTINGS_GLOBAL_PROFILE = $profileRoot
dotnet run --project src/settings-winui3/FusionSettings.Core.Tests
```

The run ends by printing `GLOBAL_EXPECT=<option>=<value>`,
`PRESENTATION_EXPECT=<option>=<value>;...` and `PUNCTUATION_EXPECT=hash=one`. Stop the Host with
its stop event (signalling `Local\FusionHost-stop-<scope>` requests the orderly shutdown that
saves state), start it again against the same profile, and confirm all three survived:

```powershell
$env:FUSION_SETTINGS_GLOBAL_EXPECT = "DefaultPageSize=6"
$env:FUSION_SETTINGS_PRESENTATION_EXPECT = "CandidateLayout=AutoScroll;FontSize=16"
$env:FUSION_SETTINGS_PUNCTUATION_EXPECT = "hash=one"
dotnet run --project src/settings-winui3/FusionSettings.Core.Tests
```

`--pipe-name` takes the **full device path** (`\\.\pipe\<name>`); a bare name fails with
`ERROR_INVALID_NAME` (123). The client takes either form.

## Where the design is written down

- Option coverage, per-item dispositions and the shared-configuration rule:
  `fusion-controller/docs/` → `evidence/settings-winui3-2026-10-21/migration-inventory.md`.
- Decisions: D085 (partially superseded), D086 (licence scope), D087 (presentation), D088 (no duplicate input-semantic store).
- Client/Host boundary and the shared-state model: `windows-architecture.md`.
- Per-level completion state: `windows-stage6-plan.md`.

## Settings row control

`SettingsRow` renders a full-width WinUI card using system theme brushes and corner radius. Set `Header`, optional `Description` and `Secondary`, optional decorative `LeadingIcon`, and `Actions` for the right side. `SetAttention(label, detail)` adds a theme-aware attention label and explanatory text. `Details` renders full-width content below the row. `SetExpandableContent(label, content)` adds an optional native expander below both areas.

The row exposes its header as the automation name and its description as help text. Each action supplies its own accessible name. Tab visits actions, details, and the expander in visual order. Space or Enter on the expander header switches between expanded and collapsed. The row follows light, dark, and high-contrast theme resources.

[Windows app settings guidance](https://learn.microsoft.com/en-us/windows/apps/design/app-settings/guidelines-for-app-settings)
