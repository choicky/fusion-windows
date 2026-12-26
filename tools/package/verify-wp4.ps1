# Stage 6 WP4 B3 — owner walkthrough for the packaging / lifecycle work package.
#
# The owner never edits a file and never types a command: this script performs
# every action itself, writes every file it needs, and accepts only Enter / y / n.
# Prompts appear in the order the owner can actually perform them, and every result
# the owner reports is captured (a y/n answer per question), not only "Enter".
#
# It records, before and after every step:
#   * C:\Program Files\Fcitx5 Fusion (version directories and their contents)
#   * HKLM/HKCU CTF TIP + COM keys (and the DLL they point at)
#   * the FusionHost scheduled task
#   * running FusionHost processes (path, user, integrity level, session)
#   * %APPDATA%\Fcitx5 (file count/size and the key files' size/mtime/hash)
#   * the machine and user PATH (to show nothing changed it)
#
# The development registration found before the run is recorded and restored at the
# end. Run it non-elevated: every elevated action is launched through UAC by the
# script itself.
#
# Fail fast: a step whose command exits non-zero stops the walkthrough at once — it
# records the step, the command and the exit code, runs the safe cleanup and asks no
# further question. Before any typing question the script asserts that the Host, the
# HKLM registration and a freshly started Notepad all belong to the installed
# version (path + manifest SHA-256), so a stale development DLL can never be
# mistaken for the installed TIP.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File verify-wp4.ps1 -PackageDir <dir with the two zips>
#   powershell -ExecutionPolicy Bypass -File verify-wp4.ps1 -Resume      # after sign-in
#   powershell -ExecutionPolicy Bypass -File verify-wp4.ps1 -DryRun      # stop at the first prompt
# Step f is skipped unless -RunRemoveUserDataStep is passed and confirmed. Pass
# the switch on the invocation that reaches step f (including a resumed run).

param(
  [string]$PackageDir = '',
  [string]$EvidenceRoot = 'C:\Users\choicky\worktmp\fusion-windows\stage6-wp4',
  [switch]$Resume,
  [switch]$DryRun,
  [switch]$RunRemoveUserDataStep
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
. (Join-Path $PSScriptRoot 'host-state.ps1')
. (Join-Path $PSScriptRoot 'walkthrough-assertions.ps1')

$installRoot = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'Fcitx5 Fusion'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$statePath = Join-Path $EvidenceRoot 'state.json'
$snapshotIndex = 0

function Write-Head([string]$text) {
  Write-Host ''
  Write-Host ('=' * 78)
  Write-Host $text
  Write-Host ('=' * 78)
}

function Ask-Enter([string]$text) {
  Write-Host ''
  Write-Host $text -ForegroundColor Cyan
  $answer = Read-Host '准备好后按 Enter（输入 n 放弃本次走查）'
  return ($answer -notmatch '^\s*[nN]\s*$')
}

function Ask-YesNo([string]$question) {
  while ($true) {
    Write-Host ''
    Write-Host $question -ForegroundColor Cyan
    $answer = Read-Host '请输入 y 或 n（若这里出现拼音候选，按两次 Enter）'
    if ($answer -match '^\s*[yY](es)?\s*$') { return $true }
    if ($answer -match '^\s*[nN](o)?\s*$') { return $false }
    Write-Host '  只接受 y 或 n。' -ForegroundColor Yellow
  }
}

# A before→after rank pair ("5→1"). A single number is rejected: the WP4 run recorded
# only "1", so the pair came from the tester's report and could not be checked, and a
# candidate that was already rank 1 proves nothing about learning.
function Ask-RankChange([string]$question, [string]$example) {
  while ($true) {
    Write-Host ''
    Write-Host $question -ForegroundColor Cyan
    $answer = (Read-Host $example).Trim()
    if ($answer -match '^(\d+)\s*(?:→|->|=>|到)\s*(\d+)$') {
      $before = [int]$Matches[1]
      $after = [int]$Matches[2]
      if ($before -le 1) {
        Write-Host '  选择前必须不在第 1 位：请换一个候选（或换一个词）再试。' -ForegroundColor Yellow
        continue
      }
      if ($after -ge $before) {
        Write-Host '  选择后的名次应更靠前（数字更小）。请确认后重新输入。' -ForegroundColor Yellow
        continue
      }
      return "$before→$after"
    }
    Write-Host '  需要“选择前→选择后”两个数字，例如 5→1。' -ForegroundColor Yellow
  }
}

# A short free-text answer (a rank, a pinyin string). It is recorded verbatim, so a
# reported observation is never reduced to "Enter".
function Ask-Text([string]$question, [string]$hint) {
  Write-Host ''
  Write-Host $question -ForegroundColor Cyan
  $answer = Read-Host $hint
  if ([string]::IsNullOrWhiteSpace($answer)) { return '(未填写)' }
  return $answer.Trim()
}

function Add-Result([string]$step, [string]$question, $answer) {
  $line = "[{0}] {1} => {2}" -f $step, $question, $answer
  Add-Content -LiteralPath $script:logPath -Value $line -Encoding UTF8
  Write-Host "  记录：$line" -ForegroundColor DarkGray
}

# The per-user input state that an uninstall must also clear: HKCU CTF\TIP (the
# EnableLanguageProfile flag) and this user's language-list tips. Recorded around the
# uninstall steps and again after the development registration is restored.
function Add-UserInputResult([string]$step, [string]$when) {
  $userInput = Get-FusionUserInputState
  Add-Result $step ("用户输入状态（{0}）" -f $when) ([ordered]@{
    Store = $userInput.Store
    ListStatus = $userInput.LanguageList.Status
    FusionLanguages = $userInput.LanguageList.Fusion
    Override = $userInput.Override
  } | ConvertTo-Json -Depth 6 -Compress)
}

function Get-UserDataSummary {
  $root = Join-Path $env:APPDATA 'Fcitx5'
  if (-not (Test-Path -LiteralPath $root)) { return 'absent' }
  $files = @(Get-ChildItem -LiteralPath $root -Recurse -File -ErrorAction SilentlyContinue)
  $lines = @("root=$root", "files=$($files.Count) bytes=$((($files | Measure-Object Length -Sum).Sum))")
  foreach ($name in @('pinyin\user.dict', 'pinyin\user.history', 'config\fcitx5\profile', 'config\fcitx5\conf\pinyin.conf')) {
    $path = Join-Path $root $name
    if (Test-Path -LiteralPath $path) {
      $file = Get-Item -LiteralPath $path
      $hash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.Substring(0, 16)
      $lines += ("{0} size={1} mtime={2:yyyy-MM-dd HH:mm:ss} sha256={3}" -f $name, $file.Length, $file.LastWriteTime, $hash)
    } else {
      $lines += "$name absent"
    }
  }
  return ($lines -join "`n")
}

function Get-InstallRootSummary {
  if (-not (Test-Path -LiteralPath $installRoot)) { return 'absent' }
  $lines = @()
  foreach ($directory in Get-ChildItem -LiteralPath $installRoot -Directory) {
    $files = @(Get-ChildItem -LiteralPath $directory.FullName -Recurse -File -ErrorAction SilentlyContinue)
    $lines += ("{0}\ files={1} bytes={2}" -f $directory.Name, $files.Count, (($files | Measure-Object Length -Sum).Sum))
    foreach ($relative in @('bin\FusionHost.exe', 'bin\FusionTsf.dll', 'bin\FusionFcitxHost.dll')) {
      $path = Join-Path $directory.FullName $relative
      if (Test-Path -LiteralPath $path) {
        $lines += ("  {0} sha256={1}" -f $relative, (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash)
      }
    }
  }
  if ($lines.Count -eq 0) { return 'empty' }
  return ($lines -join "`n")
}

# The version directories under the install root, as names. A leftover directory
# from an earlier install is visible here before and after a step, which is how the
# walkthrough records whether install.ps1's cleanup removed it.
function Get-VersionDirectories {
  if (-not (Test-Path -LiteralPath $installRoot)) { return @() }
  return @(Get-ChildItem -LiteralPath $installRoot -Directory | ForEach-Object { $_.Name })
}

function New-Snapshot([string]$label) {
  $script:snapshotIndex++
  $name = '{0:d2}-{1}.txt' -f $script:snapshotIndex, $label
  $lines = @()
  $lines += "label: $label"
  $lines += "time: $((Get-Date).ToString('o'))"
  $lines += "elevated: $(Test-FusionElevated)"
  $lines += "user: $([System.Security.Principal.WindowsIdentity]::GetCurrent().Name)"
  $lines += "session: $((Get-Process -Id $PID).SessionId)"
  $lines += ''
  $lines += '--- install root ---'
  $lines += Get-InstallRootSummary
  $lines += ''
  $lines += '--- registration ---'
  $registration = Get-FusionRegistrationSnapshot
  foreach ($arch in 'x64','x86') {
    $lines += "--- $arch ---"
    foreach ($entry in $registration.Registration[$arch]) {
      $lines += ("{0} COM={1} DLL={2} exists={3} TIP={4} category={5} languages={6}" -f
        $entry.Hive, $entry.ComKey, $entry.Dll, $entry.DllExists, $entry.TipKey, $entry.Category,
        (($entry.Languages | ForEach-Object { "$($_.Language):$($_.Profile):Enable=$($_.Enable)" }) -join ','))
      $lines += "store=$($entry.StoreStatus)"
    }
  }
  $lines += ''
  $lines += '--- scheduled task ---'
  $task = Get-FusionScheduledTask
  if ($task) {
    $lines += ("name={0} state={1} execute={2} args={3} user={4} group={5} logon={6} runLevel={7} instances={8} timeLimit={9} lastResult={10}" -f
      $task.TaskName, $task.State, $task.Execute, $task.Arguments, $task.UserId, $task.GroupId,
      $task.LogonType, $task.RunLevel, $task.Instances, $task.TimeLimit, $task.LastResult)
  } else {
    $lines += 'absent'
  }
  $lines += ''
  $lines += '--- FusionHost processes ---'
  $hosts = @(Get-FusionHostState)
  if ($hosts.Count -eq 0) {
    $lines += 'none'
  } else {
    foreach ($process in $hosts) {
      $lines += ("pid={0} session={1} user={2} integrity={3} path={4}" -f
        $process.Id, $process.SessionId, $process.User, $process.Integrity, $process.Path)
    }
  }
  $lines += ''
  $lines += '--- %APPDATA%\Fcitx5 ---'
  $lines += Get-UserDataSummary
  $lines += ''
  $lines += '--- PATH ---'
  $lines += "machine=$([Environment]::GetEnvironmentVariable('PATH', 'Machine'))"
  $lines += "user=$([Environment]::GetEnvironmentVariable('PATH', 'User'))"
  $text = $lines -join "`n"
  Set-Content -LiteralPath (Join-Path $script:snapshotDir $name) -Value $text -Encoding UTF8
  Add-Content -LiteralPath $script:logPath -Value "`n### SNAPSHOT $name`n$text" -Encoding UTF8
  Write-Host "  状态已记录：$name" -ForegroundColor DarkGray
  return $text
}

# The registration a normal desktop process resolves, from the shared helpers:
# HKLM, HKCU and the effective DLL (a per-user class shadows HKLM). Recorded at
# every step that also asserts the registration, so a stale override is visible.
function Add-EffectiveRegistrationResult([string]$Step) {
  foreach ($arch in 'x64','x86') {
    $effective = Get-FusionEffectiveDll -Roots (Get-FusionRegistrationRoots -Arch $arch)
    $stale = Test-FusionStaleUserComOverride -Effective $effective
    Add-Result $Step "$arch 断言：有效注册（host-state.ps1）" ("HKLM={0} HKCU={1} effective={2} source={3} stale={4}" -f
      $(if ($effective.HklmDll) { $effective.HklmDll } else { '(none)' }),
      $(if ($effective.HkcuKey) { $effective.HkcuDll } else { 'none' }),
      $(if ($effective.EffectiveDll) { $effective.EffectiveDll } else { '(none)' }),
      $effective.Source, $stale)
  }
}

# --- fail fast -------------------------------------------------------------
#
# A step whose command exits non-zero stops the walkthrough immediately: the step,
# the command and the exit code are recorded, the safe cleanup runs, and the owner
# is never asked another question. The 11:55 run kept asking typing questions after
# install.ps1 had exited 1; that must be impossible.

function Invoke-SafeRestore {
  param([string]$Step)
  # 1. Stop a Host started from the install root, through its own stop event.
  if (Test-Path -LiteralPath $installRoot) {
    $stop = Stop-FusionHostOrderly -InstallRoot $installRoot
    if ($stop.Found) {
      Add-Result $Step '中止清理：停止已安装的 Host' ("signalled={0} exited={1} after {2} ms" -f $stop.Signalled, $stop.Exited, $stop.WaitedMs)
    }
  }
  # 2. Put the development registration back only if this run changed it.
  $dev = $null
  if ($state) { $dev = $state.devRegistration }
  if ($dev) {
    $current = Get-FusionRegisteredDll
    if ($current -and $current -ne $dev -and (Test-Path -LiteralPath $dev)) {
      $code = Invoke-ElevatedScript -ScriptPath (Join-Path $repoRoot 'tools\tsf\register.ps1') `
        -Parameters @{ DllPath = $dev } -LogName 'restore-registration-abort.log'
      Add-Result $Step '中止清理：恢复开发注册' ("exit={0} dll={1}" -f $code, $dev)
    } else {
      Add-Result $Step '中止清理：开发注册无需恢复' ("current={0}" -f $current)
    }
  }
  # %APPDATA%\Fcitx5 is never touched by cleanup.
}

function Stop-Walkthrough {
  param([string]$Step, [string]$Command, [int]$Code, [string]$Detail = '')
  $line = "command=$Command exit=$Code"
  if ($Detail) { $line = "$line detail=$Detail" }
  Add-Result $Step 'ABORT（中止走查）' $line
  Write-Host ''
  Write-Host ("走查中止（步骤 {0}）。" -f $Step) -ForegroundColor Red
  Write-Host ("  命令：{0}" -f $Command) -ForegroundColor Red
  Write-Host ("  退出码：{0}" -f $Code) -ForegroundColor Red
  if ($Detail) { Write-Host ("  原因：{0}" -f $Detail) -ForegroundColor Red }
  Write-Host '  不会再向你提任何问题。' -ForegroundColor Red
  Invoke-SafeRestore -Step $Step
  Write-Host ("证据目录：{0}" -f $script:runDir)
  exit $Code
}

function Assert-StepExit {
  param([string]$Step, [string]$Command, [int]$Code)
  if ($Code -ne 0) { Stop-Walkthrough -Step $Step -Command $Command -Code $Code }
}

# Host and registration only - no Notepad. Used after the upgrade in step (d): every
# Notepad window on this machine lives in one process, and the still-open window keeps
# the wp4.1 DLL loaded in it, so a Notepad module assertion at that point could only
# fail. The new DLL is proven later, in a process started after the old one exited.
function Assert-HostAndRegistration {
  param([string]$Step, [string]$VersionDir, [string]$ManifestPath)
  $result = Test-InstalledTipInUse -VersionDir $VersionDir -ManifestPath $ManifestPath -SkipNotepad
  if ($result.Host) {
    Add-Result $Step '断言：Host' ("pid={0} path={1} integrity={2} session={3} user={4}" -f
      $result.Host.Id, $result.Host.Path, $result.Host.Integrity, $result.Host.SessionId, $result.Host.User)
  } else {
    Add-Result $Step '断言：Host' 'none'
  }
  Add-Result $Step '断言：注册' ("HKLM={0} HKCU={1} expected={2}" -f
    $result.Registration.Hklm, $(if ($result.Registration.Hkcu) { $result.Registration.Hkcu } else { '(none)' }), $result.Dll)
  Add-EffectiveRegistrationResult -Step $Step
  Add-Result $Step '断言：记事本模块（本步不查）' $result.NotepadReason
  if (-not $result.Ok) {
    Stop-Walkthrough -Step $Step -Command ("assert Host and registration for $VersionDir") -Code 8 `
      -Detail ($result.Failures -join '; ')
  }
  return $result
}

# Asks the owner to close every Notepad window and waits, bounded, until no Notepad
# window is open and no Notepad process holds a Fusion DLL that would poison the next
# check. Nothing is ever killed.
#
# `ExpectedDll` is the build the next check wants (a process that already has it is
# harmless); `RequireNoFusionDll` is for the steps that need the files released.
function Confirm-NoNotepad {
  param(
    [string]$Step,
    [string]$ExpectedDll = '',
    [switch]$RequireNoFusionDll,
    [switch]$Fatal = $true,
    [int]$Rounds = 3,
    [int]$TimeoutMs = 30000
  )
  # Not `$state`: that is the walkthrough's own state object at script scope.
  $notepadState = $null
  for ($round = 1; $round -le $Rounds; $round++) {
    if ($round -eq 1) {
      Write-Host '请关闭每一个记事本窗口。如果窗口里有多个标签页，先逐个关掉（Ctrl+W），'
      Write-Host '或者在关闭窗口时确认“关闭所有标签页”——否则这个进程不会退出。'
      Write-Host '然后按 Enter。'
    } else {
      Write-Host '还有记事本没有关掉（脚本不会替你关闭）：' -ForegroundColor Yellow
      foreach ($window in $notepadState.Windows) { Write-Host ("  窗口 pid={0} 标题='{1}'" -f $window.Id, $window.Title) }
      foreach ($foreign in $notepadState.Foreign) { Write-Host ("  进程 pid={0} 仍加载 {1}" -f $foreign.Id, $foreign.Loaded) }
      Write-Host '请全部关闭后按 Enter。'
    }
    if (-not (Ask-Enter '关闭后按 Enter，脚本会再核对一次。')) { Write-Host '已放弃。'; exit 0 }
    $notepadState = Wait-NotepadStateClear -ExpectedDll $ExpectedDll -RequireNoFusionDll:$RequireNoFusionDll -TimeoutMs $TimeoutMs
    if ($notepadState.Clear) {
      Add-Result $Step '记事本状态：已全部关闭，且没有进程占着旧 DLL' ("round={0} remaining processes={1}" -f $round, $notepadState.Processes.Count)
      return $notepadState
    }
  }
  Add-Result $Step '记事本状态：仍有窗口或旧 DLL 被占用' ("windows={0} foreign={1}" -f
    (($notepadState.Windows | ForEach-Object { "$($_.Id)" }) -join ','),
    (($notepadState.Foreign | ForEach-Object { "$($_.Id):$($_.Loaded)" }) -join ','))
  if ($Fatal) {
    Stop-Walkthrough -Step $Step -Command 'wait until every Notepad window is closed and no old DLL is loaded' -Code 8 `
      -Detail ("still open: " + (($notepadState.Windows | ForEach-Object { "pid=$($_.Id) '$($_.Title)'" }) -join '; ') +
        "; still holding a Fusion DLL: " + (($notepadState.Foreign | ForEach-Object { "pid=$($_.Id) $($_.Loaded)" }) -join '; '))
  }
  return $notepadState
}

# The item-3 assertion, recorded and fatal on mismatch. Returns the check result so
# the step can reuse the Notepad it started.
#
# Two things this has to get right on this machine:
#   * the process inspected is the one that owns the Notepad *window*, not the launcher
#     PID that Process.Start returned (the packaged Windows 11 Notepad hands the window
#     to another process and the launcher exits);
#   * a Notepad loads the TIP only once the input method is active in it, so a "not
#     loaded" result asks the owner to check the taskbar indicator first (Win+Space
#     cycles, so it must only be pressed if Fusion is not already selected), then type
#     a few letters, and only then re-checks — bounded. Any other failure stops at once.
function Assert-InstalledTipInUse {
  param([string]$Step, [string]$VersionDir, [string]$ManifestPath, [int]$NotepadId = 0)
  $result = Test-InstalledTipInUse -VersionDir $VersionDir -ManifestPath $ManifestPath -NotepadId $NotepadId
  for ($attempt = 1; $attempt -le 3; $attempt++) {
    $onlyNotLoaded = (-not $result.Ok) -and ($result.Failures.Count -eq 1) -and
      ($result.Failures[0] -like '*FusionTsf.dll is not loaded*')
    if (-not $onlyNotLoaded) { break }
    Write-Host ''
    Write-Host '那个记事本窗口还没有加载 Fusion 的 DLL。请按这个顺序做（不要跳步）：' -ForegroundColor Yellow
    Write-Host '  1. 先看任务栏右下角的输入指示器：如果它已经是 Fusion，就不要按 Win+空格（会切走）。'
    Write-Host '     只有当它不是 Fusion 时，才按一次 Win+空格 切到 Fusion。'
    Write-Host '  2. 在刚才那个记事本里输入几个字母（例如 nihao），让输入法真正被激活。'
    Write-Host '  3. 再回到本窗口按 Enter，脚本会重新核对那个记事本进程加载的 DLL。'
    if (-not (Ask-Enter '做完上面三步后按 Enter。')) { Write-Host '已放弃。'; exit 0 }
    $result = Test-InstalledTipInUse -VersionDir $VersionDir -ManifestPath $ManifestPath -NotepadId $result.Notepad.Id
  }
  if ($result.Host) {
    Add-Result $Step '断言：Host' ("pid={0} path={1} integrity={2} session={3} user={4}" -f
      $result.Host.Id, $result.Host.Path, $result.Host.Integrity, $result.Host.SessionId, $result.Host.User)
  } else {
    Add-Result $Step '断言：Host' 'none'
  }
  Add-Result $Step '断言：注册' ("HKLM={0} HKCU={1} expected={2}" -f
    $result.Registration.Hklm, $(if ($result.Registration.Hkcu) { $result.Registration.Hkcu } else { '(none)' }), $result.Dll)
  Add-EffectiveRegistrationResult -Step $Step
  Add-Result $Step '断言：记事本进程的选择' $(if ($result.Notepad) {
      "checked pid={0} path={1} title='{2}' because={3}; launcher pid={4}; visible Notepad windows={5}" -f
        $result.Notepad.Id, $result.Notepad.Path, $result.Notepad.Title, $result.NotepadReason, $result.LauncherPid,
        (($result.NotepadCandidates | ForEach-Object { "$($_.Id)" }) -join ',')
    } else {
      "not checked: $($result.NotepadReason)"
    })
  Add-Result $Step '断言：记事本模块' $(if ($result.Notepad) {
      "pid={0} loaded={1} expected={2} sha256={3}" -f $result.Notepad.Id, $result.Loaded, $result.Dll, $result.Sha256
    } else {
      'not checked (an earlier assertion failed)'
    })
  if (-not $result.Ok) {
    Stop-Walkthrough -Step $Step -Command ("assert installed TIP in use from $VersionDir") -Code 8 `
      -Detail ($result.Failures -join '; ')
  }
  return $result
}

function Get-PackageVersion([string]$zipPath) {
  Add-Type -AssemblyName System.IO.Compression.FileSystem
  $archive = [System.IO.Compression.ZipFile]::OpenRead($zipPath)
  try {
    $entry = $archive.Entries | Where-Object { $_.FullName -eq 'package.json' } | Select-Object -First 1
    if (-not $entry) { throw "package.json not found in $zipPath" }
    $reader = New-Object System.IO.StreamReader($entry.Open())
    try { $manifest = $reader.ReadToEnd() | ConvertFrom-Json } finally { $reader.Dispose() }
    return $manifest
  } finally { $archive.Dispose() }
}

# ---------------------------------------------------------------------------
# Run directory / state
# ---------------------------------------------------------------------------

if ($Resume) {
  if (-not (Test-Path -LiteralPath $statePath)) { throw "No state file to resume: $statePath" }
  $state = Get-Content -LiteralPath $statePath -Raw | ConvertFrom-Json
  $script:runDir = $state.runDir
  $script:snapshotDir = $state.snapshotDir
  $script:logPath = $state.logPath
  $PackageDir = $state.packageDir
} else {
  $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
  $script:runDir = Join-Path $EvidenceRoot "wp4-run-$stamp"
  $script:snapshotDir = Join-Path $script:runDir 'snapshots'
  $script:logPath = Join-Path $script:runDir 'verify-wp4.log'
  New-Item -ItemType Directory -Force $script:snapshotDir | Out-Null
  if (-not $PackageDir) { throw 'PackageDir is required (directory containing the wp4.1 and wp4.2 zips)' }
  $PackageDir = (Resolve-Path -LiteralPath $PackageDir).Path
  $state = $null
}

Write-Head 'Stage 6 WP4 安装与生命周期走查'
Write-Host "证据目录: $script:runDir"
Write-Host "日志:     $script:logPath"
Write-Host '提示：输入法是全局的。如果在本窗口输入 y/n 时出现拼音候选，按两次 Enter（先上屏、再确认）。'

# ---------------------------------------------------------------------------
# Fresh run: identify the packages and record the pre-run state
# ---------------------------------------------------------------------------

if (-not $Resume) {
  $zips = @(Get-ChildItem -LiteralPath $PackageDir -Filter 'fusion-*.zip' | Sort-Object Name)
  if ($zips.Count -lt 2) { throw "Expected two packages in $PackageDir, found $($zips.Count)" }
  $first = $zips[0]
  $second = $zips[-1]
  $firstManifest = Get-PackageVersion $first.FullName
  $secondManifest = Get-PackageVersion $second.FullName
  Write-Host "包 1: $($first.Name)  version=$($firstManifest.version) commit=$($firstManifest.sourceCommit)"
  Write-Host "包 2: $($second.Name)  version=$($secondManifest.version) commit=$($secondManifest.sourceCommit)"

  $extractRoot = Join-Path $script:runDir 'packages'
  New-Item -ItemType Directory -Force $extractRoot | Out-Null
  Expand-Archive -LiteralPath $first.FullName -DestinationPath (Join-Path $extractRoot $firstManifest.version) -Force
  Expand-Archive -LiteralPath $second.FullName -DestinationPath (Join-Path $extractRoot $secondManifest.version) -Force

  Add-Content -LiteralPath $script:logPath -Value "package1=$($first.Name) version=$($firstManifest.version) sha256=$((Get-FileHash -LiteralPath $first.FullName -Algorithm SHA256).Hash)" -Encoding UTF8
  Add-Content -LiteralPath $script:logPath -Value "package2=$($second.Name) version=$($secondManifest.version) sha256=$((Get-FileHash -LiteralPath $second.FullName -Algorithm SHA256).Hash)" -Encoding UTF8

  # The development registration that exists before the run, restored at the end.
  $dev = Get-FusionRegisteredDll
  Write-Host "走查前的开发注册: $dev"
  New-Snapshot 'before'
  $state = [pscustomobject]@{
    runDir          = $script:runDir
    snapshotDir     = $script:snapshotDir
    logPath         = $script:logPath
    packageDir      = $PackageDir
    version1        = $firstManifest.version
    version2        = $secondManifest.version
    package1        = $first.Name
    package2        = $second.Name
    package1Path    = (Join-Path $extractRoot $firstManifest.version)
    package2Path    = (Join-Path $extractRoot $secondManifest.version)
    devRegistration = $dev
    stage           = 'a'
    c2              = $null
    c3              = $null
  }
  $state | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $statePath -Encoding UTF8
} else {
  Write-Host "继续走查（步骤 $($state.stage)）"
  New-Snapshot ("resume-" + $state.stage)
}

$version1 = $state.version1
$version2 = $state.version2
$version1Dir = Join-Path $installRoot $version1
$version2Dir = Join-Path $installRoot $version2
$install1 = Join-Path $state.package1Path 'install.ps1'
$install2 = Join-Path $state.package2Path 'install.ps1'
$uninstall2 = Join-Path $version2Dir 'uninstall.ps1'

# ---------------------------------------------------------------------------
# a. install wp4.1
# ---------------------------------------------------------------------------

if ($state.stage -eq 'a') {
  Write-Head '步骤 a：安装 wp4.1'
  Write-Host '接下来会弹出一次 UAC，请允许。安装完成后会自动启动 Host（无窗口、普通权限）。'
  Write-Host '脚本随后会自己打开一个新的记事本，核对它的窗口所属进程加载的 DLL 与 Host，再请你输入。'
  if ($DryRun) {
    Write-Host ''
    Write-Host 'DRY RUN：已到达第一个所有者提示，未执行任何安装。' -ForegroundColor Yellow
    Write-Host ("将要执行的命令：powershell -File `"{0}`" {1}（提权）" -f $install1, (Format-ArgumentList -Parameters @{ PackageDir = $state.package1Path }))
    exit 0
  }
  if (-not (Ask-Enter '按 Enter 开始安装 wp4.1（UAC 确认后自动继续）。')) { Write-Host '已放弃。'; exit 0 }
  # A version directory left behind by an earlier, failed install: recorded before
  # and after, so the record shows whether install.ps1 removed it as an older,
  # unused version.
  $dirsBefore = @(Get-VersionDirectories)
  Add-Result 'a' '安装前的版本目录' $(if ($dirsBefore.Count -gt 0) { $dirsBefore -join ', ' } else { '(none)' })
  $install1Command = "install.ps1 $(Format-ArgumentList -Parameters @{ PackageDir = $state.package1Path })"
  $code = Invoke-ElevatedScript -ScriptPath $install1 -Parameters @{ PackageDir = $state.package1Path } `
    -LogName 'install-wp4.1.log' -TranscriptPath (Join-Path $script:runDir "install-$version1.log")
  Add-Result 'a' 'install.ps1 退出码' $code
  Assert-StepExit -Step 'a' -Command $install1Command -Code $code
  New-Snapshot 'after-install-wp4.1'

  $dirsAfter = @(Get-VersionDirectories)
  $leftovers = @($dirsBefore | Where-Object { $_ -ne $version1 })
  $survivors = @($leftovers | Where-Object { $dirsAfter -contains $_ })
  Add-Result 'a' '安装后是否清掉了旧版本目录' ("leftover-before={0} still-present={1}" -f
    $(if ($leftovers.Count -gt 0) { $leftovers -join ',' } else { 'none' }),
    $(if ($survivors.Count -gt 0) { $survivors -join ',' } else { 'none' }))
  # R34: the task must carry the logon trigger and the User32 1077/1073 event trigger (a
  # cancelled logoff, and a cancelled restart/shutdown); the walkthrough records both, so a
  # missing event trigger is visible in the evidence.
  $task = Get-FusionScheduledTask
  Add-Result 'a' '计划任务（登录触发器 + R34 取消注销/重启事件触发器）' $(if ($task) {
      "triggers=$($task.Triggers) count=$($task.TriggerCount) instances=$($task.Instances) runLevel=$($task.RunLevel) subscription=$($task.EventSubscription)"
    } else { 'absent' })
  if (-not $task -or $task.EventSubscription -notmatch '1077' -or $task.EventSubscription -notmatch '1073') {
    Stop-Walkthrough -Step 'a' -Command 'require the User32 1077/1073 event trigger on the task' -Code 8 `
      -Detail ("triggers={0} subscription='{1}'" -f $(if ($task) { $task.Triggers } else { 'absent' }),
        $(if ($task) { $task.EventSubscription } else { '' }))
  }

  Write-Host ''
  Write-Host '接下来脚本会自己打开一个新的记事本。请先关掉所有记事本窗口：'
  Write-Host '这台机器上所有记事本窗口都在同一个进程里，旧窗口会让新窗口继续加载旧的 DLL。'
  $null = Confirm-NoNotepad -Step 'a' -ExpectedDll (Join-Path $version1Dir 'bin\FusionTsf.dll')
  Write-Host '新记事本打开后：先看任务栏右下角的输入指示器——已经是 Fusion 就不要按 Win+空格（会切走），'
  Write-Host '只有不是 Fusion 时才按一次；然后在记事本里输入几个字母（例如 nihao），再回到本窗口按 Enter。'
  $check = Assert-InstalledTipInUse -Step 'a' -VersionDir $version1Dir -ManifestPath (Join-Path $state.package1Path 'package.json')
  Write-Host ''
  Write-Host '请在新打开的记事本中输入 nihao 并按空格。如果输入法不是 Fusion，请按 Win+空格 切换。'
  Add-Result 'a' '记事本 nihao → 你好' (Ask-YesNo '记事本里输入 nihao + 空格，是否得到“你好”？')
  Add-Result 'a' '当前输入法是拼音（不是双拼）' (Ask-YesNo '当前输入法是拼音（不是双拼）？')
  $state.stage = 'b'
  $state | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $statePath -Encoding UTF8
}

# ---------------------------------------------------------------------------
# b. second start attempt
# ---------------------------------------------------------------------------

if ($state.stage -eq 'b') {
  Write-Head '步骤 b：第二次启动尝试'
  Write-Host '脚本会再运行一次计划任务，并直接启动一次 FusionHost.exe；两者都不应产生第二个服务端。'
  if (-not (Ask-Enter '按 Enter 继续（无需操作）。')) { Write-Host '已放弃。'; exit 0 }

  if (-not (Get-FusionScheduledTask)) {
    Stop-Walkthrough -Step 'b' -Command 'Get-ScheduledTask FusionHost' -Code 8 `
      -Detail 'the logon task created in step a is missing'
  }
  Start-ScheduledTask -TaskName 'FusionHost'
  Start-Sleep -Seconds 3
  $afterTask = @(Get-FusionHostState)
  Add-Result 'b' '再次运行任务后的 Host 进程数' $afterTask.Count

  $psi = New-Object System.Diagnostics.ProcessStartInfo
  $psi.FileName = Join-Path $version1Dir 'bin\FusionHost.exe'
  $psi.UseShellExecute = $false
  $psi.RedirectStandardError = $true
  $psi.RedirectStandardOutput = $true
  $psi.WorkingDirectory = $version1Dir
  $direct = [System.Diagnostics.Process]::Start($psi)
  # Read asynchronously: a synchronous ReadToEnd would block forever if this process
  # did *not* exit, and "it stayed alive" is exactly the failure this step looks for.
  $stderrTask = $direct.StandardError.ReadToEndAsync()
  $stdoutTask = $direct.StandardOutput.ReadToEndAsync()
  $exited = $direct.WaitForExit(15000)
  if (-not $exited) {
    # Never kill it: if it really became a second server, ask it to stop the way
    # install/uninstall do.
    $stop = Stop-FusionHostOrderly -InstallRoot $version1Dir
    Add-Result 'b' '第二次启动的进程 15 s 内没有退出（本应是第二个服务端被拒绝）' `
      ("pid={0} stop-signalled={1} exited={2}" -f $direct.Id, $stop.Signalled, $stop.Exited)
    $exited = $direct.WaitForExit($script:FusionOrderlyStopMs)
  }
  $stderr = ''
  if ($exited) {
    try { $stderr = $stderrTask.Result } catch { $stderr = "(stderr unavailable: $($_.Exception.Message))" }
    Add-Result 'b' '直接启动 FusionHost.exe 的退出码' $direct.ExitCode
  } else {
    Add-Result 'b' '直接启动 FusionHost.exe 的退出码' 'still running after 35 s'
  }
  Add-Result 'b' '直接启动的 stderr' ($stderr.Trim() -replace "`r?`n", ' | ')
  New-Snapshot 'after-second-start'
  $afterDirect = @(Get-FusionHostState)
  Add-Result 'b' '直接启动后的 Host 进程数' $afterDirect.Count
  Add-Result 'b' '输入仍然正常' (Ask-YesNo '记事本里继续输入中文，是否仍然正常？')
  $state.stage = 'c'
  $state | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $statePath -Encoding UTF8
}

# ---------------------------------------------------------------------------
# c. sign out / sign in
# ---------------------------------------------------------------------------

if ($state.stage -eq 'c') {
  Write-Head '步骤 c：造学习记录，然后注销并重新登录'
  # The learning must be produced with a Host that is already running, in the order
  # the owner can actually do it.
  $hosts = @(Get-FusionHostState)
  Add-Result 'c' '造学习记录前的 Host 进程数' $hosts.Count
  if ($hosts.Count -eq 0) {
    Stop-Walkthrough -Step 'c' -Command 'require a running Host before the learning prompt' -Code 8 `
      -Detail 'no FusionHost is running; steps a/b did not leave one'
  }
  Write-Host '请打开记事本，用 Fusion 输入法输入一个词，**选一个不在第 1 位的候选**（例如输入 shi，'
  Write-Host '它的候选不止一个，挑一个不在第 1 位的），并记住选择前它是第几位、选择后升到第几位。'
  Write-Host '脚本会记录你报告的名次，再请你注销。'
  Add-Result 'c' '学习用的拼音串' (Ask-Text '你输入的拼音串是什么？' '直接输入拼音串，例如 shi')
  Add-Result 'c' '候选名次变化（选择前→选择后）' (Ask-RankChange '该候选学习前在第几位、选择后升到第几位？' '例如 5→1')
  if (-not (Ask-Enter '记录好名次后按 Enter，脚本会保存当前用户数据状态。')) { Write-Host '已放弃。'; exit 0 }
  New-Snapshot 'before-signout'
  $state.stage = 'c-resume'
  $state | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $statePath -Encoding UTF8

  Write-Head '现在请注销，然后重新登录'
  Write-Host '1. 先保存或关闭记事本里要保留的内容；本脚本窗口会被注销结束。'
  Write-Host '2. 开始菜单 → 用户头像 → 注销。'
  Write-Host '3. 重新登录后，打开 PowerShell，运行：'
  Write-Host ''
  Write-Host ("   powershell -ExecutionPolicy Bypass -File `"{0}`" -Resume" -f $PSCommandPath) -ForegroundColor Yellow
  Write-Host ''
  Write-Host "证据目录：$script:runDir"
  exit 0
}

if ($state.stage -eq 'c-resume') {
  Write-Head '步骤 c（续）：登录后的状态'
  New-Snapshot 'after-signin'
  Write-Host '登录后任务应已启动 Host。接下来脚本会自己打开一个新的记事本，请先关掉所有记事本窗口。'
  $null = Confirm-NoNotepad -Step 'c' -ExpectedDll (Join-Path $version1Dir 'bin\FusionTsf.dll')
  $check = Assert-InstalledTipInUse -Step 'c' -VersionDir $version1Dir -ManifestPath (Join-Path $state.package1Path 'package.json')
  Write-Host ''
  Write-Host '请在新打开的记事本里输入同样的拼音串，确认输入法仍可用，并检查刚才学习过的候选现在排第几位。'
  Add-Result 'c' '登录后输入可用' (Ask-YesNo '登录后记事本里输入中文是否正常？')
  Add-Result 'c' '登录后该候选的名次' (Ask-Text '现在同一个候选排在第几位？' '例如 1')
  Add-Result 'c' '注销前的学习在登录后仍在（R26）' (Ask-YesNo '与注销前选择后的名次相比，学习结果是否保住了？')
  $state.stage = 'c2'
  $state | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $statePath -Encoding UTF8
}

# ---------------------------------------------------------------------------
# c2. a cancelled logoff must not stop the Host
# ---------------------------------------------------------------------------

if ($state.stage -eq 'c2') {
  Write-Head '步骤 c2：取消一次注销，Host 必须仍在运行'
  Write-Host '注销可以在发出后仍被取消。Host 不能在这种取消后消失。'
  $before = @(Get-FusionHostState)
  $beforeIds = ($before | ForEach-Object { $_.Id } | Sort-Object) -join ','
  Add-Result 'c2' '取消注销前的 Host pid' $beforeIds
  if ($before.Count -eq 0) {
    Stop-Walkthrough -Step 'c2' -Command 'require a running Host to cancel a logoff' -Code 8 `
      -Detail 'no FusionHost is running'
  }

  # The blocker is ours, not the application's: the packaged Windows 11 Notepad
  # restores unsaved text and does not prompt on sign-out, so it cannot hold one.
  $blocker = Start-ShutdownBlocker
  Add-Result 'c2' '阻断窗口已创建' ("started={0} alive={1} handle=0x{2:X}" -f
    $blocker.Started, $blocker.State.Alive, $blocker.State.Handle.ToInt64())
  Add-Result 'c2' '阻断窗口已登记阻止原因（ShutdownBlockReasonQuery）' ("reason='{0}' registered={1}" -f
    $blocker.State.Reason, $blocker.State.BlockRegistered)
  if (-not $blocker.Started -or -not $blocker.State.Alive -or -not $blocker.State.BlockRegistered) {
    Stop-Walkthrough -Step 'c2' -Command 'start the shutdown blocker and register its block reason' -Code 8 `
      -Detail ("started={0} alive={1} reason='{2}'" -f $blocker.Started, $blocker.State.Alive, $blocker.State.Reason)
  }
  $query = Test-ShutdownBlockerBlocksSessionEnd
  Add-Result 'c2' '阻断窗口对 WM_QUERYENDSESSION 的回答' ("returnedTrue={0} blocks={1}" -f $query.ReturnedTrue, $query.Blocks)
  if (-not $query.Blocks) {
    Stop-Walkthrough -Step 'c2' -Command 'send WM_QUERYENDSESSION to the blocker' -Code 8 `
      -Detail 'the blocker answered TRUE, so it would not hold the sign-out'
  }

  # The baseline for the evidence-based verdict. The WP4 run decided "was the sign-out
  # cancelled?" from the tester's impression and got it wrong, because the terminal closed
  # even though Cancel worked: the session, its logon time and the User32 1077 record are
  # what settle it.
  $session = Get-SessionIdentity
  $lastCancel = Get-LastCancelEvent -EventId 1077
  $saveBefore = Get-FusionSaveStamp
  Add-Result 'c2' '注销前的会话（session id + 登录时间）' ("session={0} logon={1}" -f $session.SessionId, $session.LogonText)
  Add-Result 'c2' '注销前最近一次 User32 1077（取消注销）' $(if ($lastCancel) {
      "time=$($lastCancel.Time.ToString('yyyy-MM-dd HH:mm:ss')) record=$($lastCancel.RecordId)"
    } else { '(none)' })
  Add-Result 'c2' '注销前的用户数据保存时间' $(if ($saveBefore) { "$($saveBefore.NewestText) $($saveBefore.File)" } else { '(no user data)' })

  # Saved before the request: if the terminal dies with the sign-out, -Resume lands on
  # 'c2-signout' and evaluates the same evidence.
  $state.stage = 'c2-signout'
  $state.c2 = [pscustomobject]@{
    SessionId      = $session.SessionId
    LogonText      = $session.LogonText
    LastCancelRecord = $(if ($lastCancel) { [long]$lastCancel.RecordId } else { [long]0 })
    HostPids       = $beforeIds
    SaveStamp      = $(if ($saveBefore) { $saveBefore.NewestText } else { '' })
  }
  $state | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $statePath -Encoding UTF8

  Write-Head '现在请注销，并在 Windows 的阻止界面里点“取消”'
  Write-Host '1. 开始菜单 → 用户头像 → 注销。'
  Write-Host '2. Windows 会显示“这些应用阻止你注销 / 关闭”之类的界面，其中一项是 "WP4 test: click Cancel"。'
  Write-Host '3. 在那个界面点“取消”（不要点“仍要注销”/“强制注销”）。'
  Write-Host ''
  Write-Host '注意：即使取消成功，本终端窗口也可能被注销流程关掉。那不代表注销成功。' -ForegroundColor Yellow
  Write-Host '脚本用证据判断：取消会写一条 User32 1077，且会话号和登录时间不变。'
  Write-Host '如果本窗口被关掉，请重新打开 PowerShell 运行：'
  Write-Host ("   powershell -ExecutionPolicy Bypass -File `"{0}`" -Resume" -f $PSCommandPath) -ForegroundColor Yellow
  if (-not (Ask-Enter '取消注销后（或重新打开终端后）按 Enter。')) { Write-Host '已放弃。'; exit 0 }
  # Fall through to the c2-signout block, which evaluates the evidence for both paths.
}

# The evidence-based (c2) verdict, reached either directly after the Cancel or through
# -Resume when the terminal died with the sign-out.
if ($state.stage -eq 'c2-signout') {
  Write-Head '步骤 c2（续）：从证据判断注销是否被取消'
  $baseline = $state.c2
  $session = Get-SessionIdentity
  $cancel = Get-LastCancelEvent -EventId 1077
  $sameSession = ($session.SessionId -eq [int]$baseline.SessionId) -and ($session.LogonText -eq [string]$baseline.LogonText)
  $newCancel = $false
  if ($cancel) { $newCancel = ([long]$cancel.RecordId -gt [long]$baseline.LastCancelRecord) }
  Add-Result 'c2' '注销后的会话（session id + 登录时间）' ("session={0} logon={1} same={2}" -f
    $session.SessionId, $session.LogonText, $sameSession)
  Add-Result 'c2' '注销后的 User32 1077（取消注销）' $(if ($cancel) {
      "time=$($cancel.Time.ToString('yyyy-MM-dd HH:mm:ss')) record=$($cancel.RecordId) newerThanBaseline=$newCancel"
    } else { '(none)' })

  if (-not $sameSession) {
    Add-Result 'c2' 'c2 结论' 'signed out — the session really ended, so the cancel was not performed; NOT EXERCISED (neither a pass nor a product failure)'
  } elseif (-not $newCancel) {
    Add-Result 'c2' 'c2 结论' 'same session but no new User32 1077 — no cancel was observed; NOT EXERCISED'
  } else {
    # The logoff was cancelled. This session must have a Host again; a new pid is expected
    # because the old Host ended with the sign-out attempt.
    $deadline = (Get-Date).AddSeconds(60)
    $hosts = @()
    while ((Get-Date) -lt $deadline) {
      $hosts = @(Get-FusionHostState | Where-Object { $_.SessionId -eq $session.SessionId })
      if ($hosts.Count -gt 0) { break }
      Start-Sleep -Milliseconds 500
    }
    $newIds = ($hosts | ForEach-Object { $_.Id } | Sort-Object) -join ','
    $saveAfter = Get-FusionSaveStamp
    Add-Result 'c2' '取消注销后本会话的 Host pid' $newIds
    Add-Result 'c2' '取消注销后本会话的 Host 路径/完整性' $(if ($hosts.Count -gt 0) {
        ($hosts | ForEach-Object { "pid=$($_.Id) path=$($_.Path) integrity=$($_.Integrity)" }) -join '; '
      } else { '(none)' })
    Add-Result 'c2' 'Host pid 变化（新的 pid 是预期的）' ("before={0} after={1}" -f $baseline.HostPids, $newIds)
    Add-Result 'c2' '用户数据保存时间（旧 Host 退出时应已保存）' $(if ($saveAfter) {
        "$($baseline.SaveStamp) → $($saveAfter.NewestText)"
      } else { '(no user data)' })
    Stop-ShutdownBlocker
    $blockerAfter = Get-ShutdownBlockerState
    Add-Result 'c2' '阻断窗口已关闭' (-not $blockerAfter.Alive)
    if ($hosts.Count -gt 0) {
      Add-Result 'c2' 'c2 结论' 'PASS — the logoff was cancelled (User32 1077, same session) and a Host is running in this session'
      Add-Result 'c2' '取消注销后输入仍可用' (Ask-YesNo '取消注销后，在记事本里输入中文是否仍然正常？')
    } else {
      Add-Result 'c2' 'c2 结论' 'FAIL — the logoff was cancelled (User32 1077) and no Host came back in this session'
      Stop-Walkthrough -Step 'c2' -Command 'require a Host after a cancelled logoff' -Code 8 `
        -Detail 'the logoff was cancelled (User32 1077, same session) and no FusionHost is running in this session'
    }
  }
  New-Snapshot 'after-cancelled-logoff'
  $state.stage = 'c3'
  $state | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $statePath -Encoding UTF8
}

# ---------------------------------------------------------------------------
# c3. cancel a restart (R34: a cancelled restart/shutdown writes User32 1073)
# ---------------------------------------------------------------------------

if ($state.stage -eq 'c3') {
  Write-Head '步骤 c3：取消一次重启，Host 必须仍在运行'
  Write-Host '注销被取消时 Windows 写 User32 1077；重启/关机被取消时写 User32 1073。'
  Write-Host '这一步取消一次重启，用同样的证据判断，然后看 Host 是否又回来了。'
  $before = @(Get-FusionHostState)
  $beforeIds = ($before | ForEach-Object { $_.Id } | Sort-Object) -join ','
  Add-Result 'c3' '取消重启前的 Host pid' $beforeIds
  if ($before.Count -eq 0) {
    Stop-Walkthrough -Step 'c3' -Command 'require a running Host to cancel a restart' -Code 8 `
      -Detail 'no FusionHost is running'
  }

  # A second blocker in the same process: (c2) already started and stopped one, and the
  # terminal survived (c2), so this is the restart case the blocker had to learn.
  $blocker = Start-ShutdownBlocker -Title 'WP4 test: cancel the restart' -Reason 'WP4 test: cancel the restart'
  Add-Result 'c3' '阻断窗口已创建（本进程第二次）' ("started={0} alive={1} handle=0x{2:X}" -f
    $blocker.Started, $blocker.State.Alive, $blocker.State.Handle.ToInt64())
  Add-Result 'c3' '阻断窗口已登记阻止原因（ShutdownBlockReasonQuery）' ("reason='{0}' registered={1}" -f
    $blocker.State.Reason, $blocker.State.BlockRegistered)
  if (-not $blocker.Started -or -not $blocker.State.Alive -or -not $blocker.State.BlockRegistered) {
    Stop-Walkthrough -Step 'c3' -Command 'start the shutdown blocker a second time and register its block reason' -Code 8 `
      -Detail ("started={0} alive={1} reason='{2}'" -f $blocker.Started, $blocker.State.Alive, $blocker.State.Reason)
  }
  $query = Test-ShutdownBlockerBlocksSessionEnd
  Add-Result 'c3' '阻断窗口对 WM_QUERYENDSESSION 的回答' ("returnedTrue={0} blocks={1}" -f $query.ReturnedTrue, $query.Blocks)
  if (-not $query.Blocks) {
    Stop-Walkthrough -Step 'c3' -Command 'send WM_QUERYENDSESSION to the blocker' -Code 8 `
      -Detail 'the blocker answered TRUE, so it would not hold the restart'
  }

  $session = Get-SessionIdentity
  $lastCancel = Get-LastCancelEvent -EventId 1073
  $saveBefore = Get-FusionSaveStamp
  Add-Result 'c3' '取消重启前的会话（session id + 登录时间）' ("session={0} logon={1}" -f $session.SessionId, $session.LogonText)
  Add-Result 'c3' '取消重启前最近一次 User32 1073' $(if ($lastCancel) {
      "time=$($lastCancel.Time.ToString('yyyy-MM-dd HH:mm:ss')) record=$($lastCancel.RecordId)"
    } else { '(none)' })
  Add-Result 'c3' '取消重启前的用户数据保存时间' $(if ($saveBefore) { "$($saveBefore.NewestText) $($saveBefore.File)" } else { '(no user data)' })

  # Saved before the request, so -Resume can evaluate the same evidence if the terminal dies
  # with the attempt (it did in one of the 2026-10-19 measurements).
  $state.stage = 'c3-restart'
  $state.c3 = [pscustomobject]@{
    SessionId        = $session.SessionId
    LogonText        = $session.LogonText
    LastCancelRecord = $(if ($lastCancel) { [long]$lastCancel.RecordId } else { [long]0 })
    HostPids         = $beforeIds
    SaveStamp        = $(if ($saveBefore) { $saveBefore.NewestText } else { '' })
  }
  $state | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $statePath -Encoding UTF8

  Write-Head '现在请发起一次重启，并在 Windows 的阻止界面里点“取消”'
  Write-Host '1. 打开开始菜单。'
  Write-Host '2. 点右下角的电源按钮。'
  Write-Host '3. 选择“重启”。'
  Write-Host '4. Windows 会显示“这些应用阻止你重启”之类的界面，其中一项是 "WP4 test: cancel the restart"。'
  Write-Host '5. 在那个界面点“取消”（不要点“仍要重启”/“强制重启”）。'
  Write-Host ''
  Write-Host '注意：即使取消成功，本终端窗口也可能被重启流程关掉。那不代表重启成功。' -ForegroundColor Yellow
  Write-Host '脚本用证据判断：取消会写一条 User32 1073，且会话号和登录时间不变。'
  Write-Host '如果本窗口被关掉，请重新打开 PowerShell 运行：'
  Write-Host ("   powershell -ExecutionPolicy Bypass -File `"{0}`" -Resume" -f $PSCommandPath) -ForegroundColor Yellow
  if (-not (Ask-Enter '取消重启后（或重新打开终端后）按 Enter。')) { Write-Host '已放弃。'; exit 0 }
  # Fall through to the c3-restart block, which evaluates the evidence for both paths.
}

# The evidence-based (c3) verdict, reached either directly after the Cancel or through
# -Resume when the terminal died with the attempt.
if ($state.stage -eq 'c3-restart') {
  Write-Head '步骤 c3（续）：从证据判断重启是否被取消'
  $baseline = $state.c3
  $session = Get-SessionIdentity
  $cancel = Get-LastCancelEvent -EventId 1073
  $sameSession = ($session.SessionId -eq [int]$baseline.SessionId) -and ($session.LogonText -eq [string]$baseline.LogonText)
  $newCancel = $false
  if ($cancel) { $newCancel = ([long]$cancel.RecordId -gt [long]$baseline.LastCancelRecord) }
  Add-Result 'c3' '取消重启后的会话（session id + 登录时间）' ("session={0} logon={1} same={2}" -f
    $session.SessionId, $session.LogonText, $sameSession)
  Add-Result 'c3' '取消重启后的 User32 1073' $(if ($cancel) {
      "time=$($cancel.Time.ToString('yyyy-MM-dd HH:mm:ss')) record=$($cancel.RecordId) newerThanBaseline=$newCancel"
    } else { '(none)' })

  if (-not $sameSession) {
    Add-Result 'c3' 'c3 结论' 'restarted — the session really ended, so the cancel was not performed; NOT EXERCISED (neither a pass nor a product failure)'
  } elseif (-not $newCancel) {
    Add-Result 'c3' 'c3 结论' 'same session but no new User32 1073 — no cancel was observed; NOT EXERCISED'
  } else {
    $deadline = (Get-Date).AddSeconds(60)
    $hosts = @()
    while ((Get-Date) -lt $deadline) {
      $hosts = @(Get-FusionHostState | Where-Object { $_.SessionId -eq $session.SessionId })
      if ($hosts.Count -gt 0) { break }
      Start-Sleep -Milliseconds 500
    }
    $newIds = ($hosts | ForEach-Object { $_.Id } | Sort-Object) -join ','
    $saveAfter = Get-FusionSaveStamp
    Add-Result 'c3' '取消重启后本会话的 Host pid' $newIds
    Add-Result 'c3' '取消重启后本会话的 Host 路径/完整性' $(if ($hosts.Count -gt 0) {
        ($hosts | ForEach-Object { "pid=$($_.Id) path=$($_.Path) integrity=$($_.Integrity)" }) -join '; '
      } else { '(none)' })
    Add-Result 'c3' 'Host pid 变化（新的 pid 是预期的）' ("before={0} after={1}" -f $baseline.HostPids, $newIds)
    Add-Result 'c3' '用户数据保存时间（旧 Host 退出时应已保存）' $(if ($saveAfter) {
        "$($baseline.SaveStamp) → $($saveAfter.NewestText)"
      } else { '(no user data)' })
    Stop-ShutdownBlocker
    $blockerAfter = Get-ShutdownBlockerState
    Add-Result 'c3' '阻断窗口已关闭' (-not $blockerAfter.Alive)
    if ($hosts.Count -gt 0) {
      Add-Result 'c3' 'c3 结论' 'PASS — the restart was cancelled (User32 1073, same session) and a Host is running in this session'
    } else {
      Add-Result 'c3' 'c3 结论' 'FAIL — the restart was cancelled (User32 1073) and no Host came back in this session'
      Stop-Walkthrough -Step 'c3' -Command 'require a Host after a cancelled restart' -Code 8 `
        -Detail 'the restart was cancelled (User32 1073, same session) and no FusionHost is running in this session'
    }
  }
  New-Snapshot 'after-cancelled-restart'
  $state.stage = 'd'
  $state | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $statePath -Encoding UTF8
}

# ---------------------------------------------------------------------------
# d. upgrade to wp4.2 with Notepad open (also Notepad A–E regression)
# ---------------------------------------------------------------------------

if ($state.stage -eq 'd') {
  Write-Head '步骤 d：在记事本保持打开的情况下升级到 wp4.2'
  Write-Host '请保持当前记事本窗口打开（不要关闭），然后按 Enter。升级会先请求旧 Host 有序停止，再安装新版本。'
  # 1. Before the upgrade: the Notepad that has the wp4.1 DLL loaded, resolved by
  # window ownership (the packaged Notepad's launcher is a different PID). If no window
  # is open, the step cannot test "old DLL against the new Host", so the owner opens one
  # and types a few letters first - that is what loads the DLL.
  $oldWindow = Resolve-NotepadWindow -TimeoutMs 1500
  $oldNotepadId = 0
  if ($oldWindow.Window) { $oldNotepadId = $oldWindow.Window.Id }
  if ($oldNotepadId -eq 0) {
    Write-Host ''
    Write-Host '现在没有打开的记事本。这一步需要一个“升级前就已经加载 wp4.1 DLL”的窗口。'
    Write-Host '请打开一个记事本，用 Fusion 输入几个字母（确认出中文），然后回到本窗口按 Enter。'
    if (-not (Ask-Enter '打开记事本并输入几个字母后按 Enter。')) { Write-Host '已放弃。'; exit 0 }
    $oldWindow = Resolve-NotepadWindow -TimeoutMs 10000
    if ($oldWindow.Window) { $oldNotepadId = $oldWindow.Window.Id }
    if ($oldNotepadId -eq 0) {
      Stop-Walkthrough -Step 'd' -Command 'resolve a Notepad window before the upgrade' -Code 8 `
        -Detail ("no Notepad window after the prompt: $($oldWindow.Reason)")
    }
  }
  Add-Result 'd' '升级前打开的记事本进程' ("pid={0} path={1} title='{2}' because={3}" -f
    $oldNotepadId, $oldWindow.Window.Path, $oldWindow.Window.Title, $oldWindow.Reason)
  $oldModule = Test-NotepadLoadedDll -ProcessId $oldNotepadId -DllPath (Join-Path $version1Dir 'bin\FusionTsf.dll') -Sha256 $null
  Add-Result 'd' '升级前该进程加载的 DLL（应为 wp4.1）' ("ok={0} loaded={1} {2}" -f $oldModule.Ok, $oldModule.Loaded, $oldModule.Reason)
  # 1b. The Host that must be stopped in order before the version switch. WP4 could not
  # exercise this (no Host was running before its step (d)); the upgrade now normally
  # starts from a running Host, because (c2) leaves one.
  $oldHosts = @(Get-FusionHostState)
  $oldHostIds = ($oldHosts | ForEach-Object { $_.Id } | Sort-Object) -join ','
  $saveBeforeUpgrade = Get-FusionSaveStamp
  Add-Result 'd' '升级前的 Host pid（应由 stop event 有序停止）' $(if ($oldHostIds) { $oldHostIds } else { '(none)' })
  Add-Result 'd' '升级前的用户数据保存时间' $(if ($saveBeforeUpgrade) { "$($saveBeforeUpgrade.NewestText) $($saveBeforeUpgrade.File)" } else { '(no user data)' })
  if (-not (Ask-Enter '记事本保持打开，按 Enter 开始升级（UAC）。')) { Write-Host '已放弃。'; exit 0 }

  # 2. Upgrade with that window open; a failure stops the walkthrough here.
  New-Snapshot 'before-upgrade'
  $install2Command = "install.ps1 $(Format-ArgumentList -Parameters @{ PackageDir = $state.package2Path })"
  $code = Invoke-ElevatedScript -ScriptPath $install2 -Parameters @{ PackageDir = $state.package2Path } `
    -LogName 'install-wp4.2.log' -TranscriptPath (Join-Path $script:runDir "install-$version2.log")
  Add-Result 'd' 'install.ps1 (wp4.2) 退出码' $code
  Assert-StepExit -Step 'd' -Command $install2Command -Code $code
  New-Snapshot 'after-upgrade'

  # 3. Host and registration only. Every Notepad window shares one process here, and
  # that process still has the wp4.1 DLL loaded, so asserting a Notepad module now
  # could only fail - the new DLL is proven in step 5, in a process started after this
  # one exited.
  $null = Assert-HostAndRegistration -Step 'd' -VersionDir $version2Dir -ManifestPath (Join-Path $state.package2Path 'package.json')

  # 3b. The old Host must have been stopped in order (stop event acknowledged, process
  # gone, Fcitx saved) before the version switch, and the new Host must be a new process.
  $oldHostAlive = @()
  foreach ($id in @($oldHostIds -split ',' | Where-Object { $_ })) {
    if (Get-Process -Id ([int]$id) -ErrorAction SilentlyContinue) { $oldHostAlive += $id }
  }
  $saveAfterUpgrade = Get-FusionSaveStamp
  $newHosts = @(Get-FusionHostState)
  $newHostIds = ($newHosts | ForEach-Object { $_.Id } | Sort-Object) -join ','
  Add-Result 'd' '升级后旧 Host 是否已退出' ("before={0} stillAlive={1}" -f
    $(if ($oldHostIds) { $oldHostIds } else { '(none)' }),
    $(if ($oldHostAlive.Count -gt 0) { $oldHostAlive -join ',' } else { 'none' }))
  Add-Result 'd' '旧 Host 退出时已保存（保存时间前进）' $(if ($saveBeforeUpgrade -and $saveAfterUpgrade) {
      "$($saveBeforeUpgrade.NewestText) → $($saveAfterUpgrade.NewestText) advanced=$($saveAfterUpgrade.NewestUtc -gt $saveBeforeUpgrade.NewestUtc)"
    } else { 'not comparable (no user data before or after)' })
  Add-Result 'd' '升级后是新 Host 进程' ("before={0} after={1} different={2}" -f
    $(if ($oldHostIds) { $oldHostIds } else { '(none)' }), $newHostIds,
    ($newHostIds -ne '' -and $newHostIds -ne $oldHostIds))
  # The upgrade must have stopped the old Host and started a new one. A recorded-only
  # result would let a failed version switch look like a pass.
  if ($oldHostAlive.Count -gt 0) {
    Stop-Walkthrough -Step 'd' -Command 'stop the old Host before the version switch' -Code 8 `
      -Detail ("pid(s) {0} were still running after the upgrade" -f ($oldHostAlive -join ','))
  }
  if (-not $newHostIds) {
    Stop-Walkthrough -Step 'd' -Command 'start a Host after the upgrade' -Code 8 `
      -Detail 'no FusionHost is running from the wp4.2 directory after the upgrade'
  }
  if ($oldHostIds -and $newHostIds -eq $oldHostIds) {
    Stop-Walkthrough -Step 'd' -Command 'restart the Host for the new version' -Code 8 `
      -Detail ("the same pid {0} is still the only Host after the upgrade" -f $newHostIds)
  }

  # 4. The still-open window: old DLL, new Host.
  Write-Host ''
  Write-Host '现在请在“仍然打开的那个记事本窗口”里输入中文（它加载的是 wp4.1 的 DLL，Host 已经是 wp4.2）。'
  Add-Result 'd' '旧记事本（旧 DLL + 新 Host）仍可输入' (Ask-YesNo '仍然打开的那个记事本，输入中文是否正常？')
  if ($oldNotepadId -gt 0) {
    $oldAlive = [bool](Get-Process -Id $oldNotepadId -ErrorAction SilentlyContinue)
    Add-Result 'd' '升级后旧记事本进程是否仍存活' $oldAlive
    $oldStill = Test-NotepadLoadedDll -ProcessId $oldNotepadId -DllPath (Join-Path $version1Dir 'bin\FusionTsf.dll') -Sha256 $null
    Add-Result 'd' '升级后该进程加载的 DLL（应仍为 wp4.1）' ("ok={0} loaded={1} {2}" -f $oldStill.Ok, $oldStill.Loaded, $oldStill.Reason)
  }
  Add-Result 'd' 'wp4.1 版本目录仍存在（应为是：仍在使用）' (Test-Path -LiteralPath $version1Dir)
  $inUseOld = Test-DirectoryInUse -Path $version1Dir
  Add-Result 'd' 'wp4.1 目录当前是否被进程占用（持有进程会列出，含 shell）' ("inUse={0} holders={1}" -f
    $inUseOld.InUse, $(if ($inUseOld.Names.Count -gt 0) { $inUseOld.Names -join ', ' } else { '(none)' }))

  # 5. A genuinely new process: close every Notepad, wait for the one holding the
  # wp4.1 DLL to exit, then open one and assert the wp4.2 DLL in it.
  Write-Host ''
  Write-Host '接下来要打开一个“全新的”记事本。这台机器上所有记事本窗口都在同一个进程里，'
  Write-Host '所以必须先让旧进程退出，否则新窗口仍会加载 wp4.1 的 DLL。'
  $null = Confirm-NoNotepad -Step 'd' -ExpectedDll (Join-Path $version2Dir 'bin\FusionTsf.dll')
  $check = Assert-InstalledTipInUse -Step 'd' -VersionDir $version2Dir -ManifestPath (Join-Path $state.package2Path 'package.json')
  Write-Host ''
  Write-Host '如果这个新记事本里字母直接上屏、没有候选（新窗口的输入法可能是关闭的，R18），' -ForegroundColor Yellow
  Write-Host '先按一次 Ctrl+Space 打开输入法，再回答下面的问题。' -ForegroundColor Yellow
  Add-Result 'd' '新记事本（新 DLL）可输入' (Ask-YesNo '新开的记事本，输入中文是否正常？')

  Write-Host ''
  Write-Host 'Notepad A–E 回归（在新记事本里逐项确认；同样地，字母直接上屏时先按 Ctrl+Space）：'
  Add-Result 'd' 'A 连续输入' (Ask-YesNo 'A 连续输入 nihao+空格 得到“你好”，无重复/丢失字符？')
  Add-Result 'd' 'B 部分选择后继续输入' (Ask-YesNo 'B 选部分候选后继续输入，最终文字正确？')
  Add-Result 'd' 'C 标点与 QuickPhrase' (Ask-YesNo 'C 输入 , 和 . 得到中文标点；输入 ; 和 www. 出现 QuickPhrase 提示？')
  Add-Result 'd' 'D 键盘选词与翻页' (Ask-YesNo 'D 数字键、空格、- = 、PageUp/PageDown、方向键选词都正确？')
  Add-Result 'd' 'E 焦点切换' (Ask-YesNo 'E 输入中途切换窗口/焦点，无跨窗口上屏、无崩溃？')

  # 7. Record whether the wp4.1 directory is free now. It is not removed here: step
  # (e)'s uninstall (or the next install) cleans it up.
  $inUseAfter = Test-DirectoryInUse -Path $version1Dir
  Add-Result 'd' 'wp4.1 目录现在是否可删除（本步不删）' ("present={0} inUse={1} holders={2}" -f
    (Test-Path -LiteralPath $version1Dir), $inUseAfter.InUse,
    $(if ($inUseAfter.Names.Count -gt 0) { $inUseAfter.Names -join ', ' } else { '(none)' }))
  $state.stage = 'e'
  $state | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $statePath -Encoding UTF8
}

# ---------------------------------------------------------------------------
# e. uninstall without -RemoveUserData
# ---------------------------------------------------------------------------

if ($state.stage -eq 'e') {
  Write-Head '步骤 e：卸载（保留用户数据）'
  Write-Host '脚本会请 Host 有序停止，然后反注册、删除计划任务、删除未被占用的版本目录。'
  Write-Host '%APPDATA%\Fcitx5 应保留。'
  # A running application keeps the DLL mapped, so its version directory cannot be
  # removed. Ask for every Notepad to be closed first; if something else still holds
  # it, uninstall reports the directory as kept and that is recorded, not forced.
  $null = Confirm-NoNotepad -Step 'e' -RequireNoFusionDll -Fatal:$false
  $inUseBeforeUninstall = Test-DirectoryInUse -Path $version2Dir
  Add-Result 'e' '卸载前 wp4.2 目录是否被进程占用（含 shell 进程）' ("inUse={0} holders={1}" -f
    $inUseBeforeUninstall.InUse,
    $(if ($inUseBeforeUninstall.Names.Count -gt 0) { $inUseBeforeUninstall.Names -join ', ' } else { '(none)' }))
  Add-UserInputResult 'e' '卸载前'
  if (-not (Ask-Enter '按 Enter 开始卸载（UAC）。')) { Write-Host '已放弃。'; exit 0 }
  $code = Invoke-ElevatedScript -ScriptPath $uninstall2 -LogName 'uninstall-keep-data.log' `
    -TranscriptPath (Join-Path $script:runDir "uninstall-$version2.log")
  Add-Result 'e' 'uninstall.ps1 退出码' $code
  Assert-StepExit -Step 'e' -Command 'uninstall.ps1' -Code $code
  New-Snapshot 'after-uninstall-keep-data'

  $stateNow = @(Get-FusionRegistrationState)
  $hklmNow = @($stateNow | Where-Object { $_.Hive -eq 'HKLM' })
  Add-Result 'e' 'x64 HKLM COM 仍存在' ($hklmNow.Count -gt 0 -and $hklmNow[0].ComKey)
  Add-Result 'e' 'x64 HKLM CLSID 仍存在' ($hklmNow.Count -gt 0 -and $hklmNow[0].ClassKey)
  $x86 = Get-FusionClass (Get-FusionRegistrationRoots -Arch x86).HklmClasses x86
  Add-Result 'e' 'x86 HKLM CLSID 仍存在' ([bool]$x86)
  Add-Result 'e' 'HKLM TIP 仍存在' ($hklmNow.Count -gt 0 -and $hklmNow[0].TipKey)
  Add-Result 'e' '计划任务仍存在' ([bool](Get-FusionScheduledTask))
  Add-Result 'e' 'Host 进程数' (@(Get-FusionHostState).Count)
  Add-Result 'e' '安装根目录仍存在' (Test-Path -LiteralPath $installRoot)
  $remaining = @(Get-VersionDirectories)
  Add-Result 'e' '卸载后残留的版本目录（被占用而保留的会出现在这里）' $(if ($remaining.Count -gt 0) { $remaining -join ', ' } else { '(none)' })
  $heldAfter = @()
  foreach ($name in $remaining) {
    $holders = Test-DirectoryInUse -Path (Join-Path $installRoot $name)
    if ($holders.InUse) { $heldAfter += ("{0} held by {1}" -f $name, ($holders.Names -join ', ')) }
  }
  Add-Result 'e' '卸载后仍被占用的版本目录与持有进程（预期结果，不是失败）' $(if ($heldAfter.Count -gt 0) { $heldAfter -join '; ' } else { '(none)' })
  Add-Result 'e' '%APPDATA%\Fcitx5 保留' (Test-Path -LiteralPath (Join-Path $env:APPDATA 'Fcitx5'))
  Add-UserInputResult 'e' '卸载后'

  $checkState = Join-Path $repoRoot 'tools\tsf\check-state.ps1'
  $checkLog = Join-Path $script:runDir 'check-state-after-uninstall.txt'
  # A native tool writing to stderr is a terminating error while the preference is
  # 'Stop'; here the exit code is the contract, and the output is evidence. The
  # preference is restored in finally so a failure cannot leave it lowered.
  $previousPreference = $ErrorActionPreference
  $checkCode = 1
  $ErrorActionPreference = 'Continue'
  try {
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $checkState *>&1 | Tee-Object -FilePath $checkLog
    $checkCode = $LASTEXITCODE
  } catch {
    Add-Result 'e' 'check-state 调用失败' $_.Exception.Message
  } finally {
    $ErrorActionPreference = $previousPreference
  }
  Add-Result 'e' 'check-state 输出已记录' ("$checkLog exit=$checkCode")
  Assert-StepExit -Step 'e' -Command "check-state.ps1" -Code $checkCode
  $state.stage = 'f'
  $state | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $statePath -Encoding UTF8
}

# ---------------------------------------------------------------------------
# f. reinstall wp4.2 and uninstall with -RemoveUserData
# ---------------------------------------------------------------------------

if ($state.stage -eq 'f') {
  if ($RunRemoveUserDataStep -and (Ask-YesNo '警告：步骤 f 将删除本机 %APPDATA%\Fcitx5 和 %LOCALAPPDATA%\Fcitx5 下的词库、学习记录和设置。确认继续吗？')) {
    if ($DryRun) {
      Write-Host 'DRY RUN：已确认步骤 f，未执行重装或删除。' -ForegroundColor Yellow
      exit 0
    }
    Write-Head '步骤 f：重装 wp4.2，再带 -RemoveUserData 卸载'
    Write-Host '请先关闭所有记事本窗口（否则重装时无法覆盖已加载的 DLL，版本目录也会被占用）。'
    $null = Confirm-NoNotepad -Step 'f' -RequireNoFusionDll
    Write-Host '接下来会弹两次 UAC：先重装 wp4.2，再带 -RemoveUserData 卸载。'
    Add-UserInputResult 'f' '重装前'
    $inUseBeforeReinstall = Test-DirectoryInUse -Path $version2Dir
    Add-Result 'f' '重装前 wp4.2 目录是否被进程占用（相同文件会被跳过，不同文件才会写）' ("present={0} inUse={1} holders={2}" -f
      (Test-Path -LiteralPath $version2Dir), $inUseBeforeReinstall.InUse,
      $(if ($inUseBeforeReinstall.Names.Count -gt 0) { $inUseBeforeReinstall.Names -join ', ' } else { '(none)' }))
    if (-not (Ask-Enter '按 Enter 开始（UAC 两次）。')) { Write-Host '已放弃。'; exit 0 }
    $reinstallCommand = "install.ps1 $(Format-ArgumentList -Parameters @{ PackageDir = $state.package2Path })"
    $code = Invoke-ElevatedScript -ScriptPath $install2 -Parameters @{ PackageDir = $state.package2Path } `
      -LogName 'reinstall-wp4.2.log' -TranscriptPath (Join-Path $script:runDir "install-$version2-reinstall.log")
    Add-Result 'f' '重装退出码' $code
    Assert-StepExit -Step 'f' -Command $reinstallCommand -Code $code
    New-Snapshot 'after-reinstall-wp4.2'
    $taskAfterReinstall = Get-FusionScheduledTask
    Add-Result 'f' '重装后的计划任务触发器（事件触发器应仍在）' $(if ($taskAfterReinstall) {
        "triggers=$($taskAfterReinstall.Triggers) subscription=$($taskAfterReinstall.EventSubscription)"
      } else { 'absent' })

    $removeCommand = "uninstall.ps1 $(Format-ArgumentList -Parameters @{ RemoveUserData = $true })"
    $code = Invoke-ElevatedScript -ScriptPath (Join-Path $version2Dir 'uninstall.ps1') -Parameters @{ RemoveUserData = $true } `
      -LogName 'uninstall-remove-data.log' -TranscriptPath (Join-Path $script:runDir "uninstall-$version2-remove-userdata.log")
    Add-Result 'f' '带 -RemoveUserData 卸载退出码' $code
    Assert-StepExit -Step 'f' -Command $removeCommand -Code $code
    New-Snapshot 'after-uninstall-remove-data'

    $afterFinal = @(Get-FusionRegistrationState | Where-Object { $_.Hive -eq 'HKLM' })
    Add-Result 'f' 'x64 HKLM COM 仍存在' ($afterFinal.Count -gt 0 -and $afterFinal[0].ComKey)
    Add-Result 'f' 'x64 HKLM CLSID 仍存在' ($afterFinal.Count -gt 0 -and $afterFinal[0].ClassKey)
    $x86 = Get-FusionClass (Get-FusionRegistrationRoots -Arch x86).HklmClasses x86
    Add-Result 'f' 'x86 HKLM CLSID 仍存在' ([bool]$x86)
    Add-Result 'f' 'HKLM TIP 仍存在' ($afterFinal.Count -gt 0 -and $afterFinal[0].TipKey)
    Add-Result 'f' '计划任务仍存在' ([bool](Get-FusionScheduledTask))
    Add-Result 'f' 'Host 进程数' (@(Get-FusionHostState).Count)
    Add-Result 'f' '安装根目录仍存在' (Test-Path -LiteralPath $installRoot)
    Add-Result 'f' '%APPDATA%\Fcitx5 已删除' (-not (Test-Path -LiteralPath (Join-Path $env:APPDATA 'Fcitx5')))
    Add-Result 'f' '%LOCALAPPDATA%\Fcitx5 已删除' (-not (Test-Path -LiteralPath (Join-Path $env:LOCALAPPDATA 'Fcitx5')))
    Add-UserInputResult 'f' '带 -RemoveUserData 卸载后'
  } else {
    $skipReason = if ($RunRemoveUserDataStep) { '未确认删除用户数据' } else { '未指定 -RunRemoveUserDataStep' }
    Add-Result 'f' '步骤 f' "SKIPPED（$skipReason）"
  }
  if ($DryRun) { exit 0 }
  $state.stage = 'restore'
  $state | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $statePath -Encoding UTF8
}

# ---------------------------------------------------------------------------
# restore the development registration
# ---------------------------------------------------------------------------

if ($state.stage -eq 'restore') {
  Write-Head '恢复走查前的开发注册'
  $dev = $state.devRegistration
  if ($dev) {
    Write-Host "恢复：$dev"
    if (Test-Path -LiteralPath $dev) {
      $register = Join-Path $repoRoot 'tools\tsf\register.ps1'
      $restoreCommand = "register.ps1 $(Format-ArgumentList -Parameters @{ DllPath = $dev })"
      $code = Invoke-ElevatedScript -ScriptPath $register -Parameters @{ DllPath = $dev } -LogName 'restore-registration.log'
      Add-Result 'restore' 'register.ps1 退出码' $code
      Assert-StepExit -Step 'restore' -Command $restoreCommand -Code $code
    } else {
      Add-Result 'restore' '开发注册 DLL 不存在，无法恢复' $dev
    }
  } else {
    Write-Host '走查前没有开发注册，无需恢复。'
    Add-Result 'restore' '走查前没有开发注册' $true
  }
  New-Snapshot 'after-restore'
  Add-UserInputResult 'restore' '恢复开发注册后'
  $state.stage = 'done'
  $state | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $statePath -Encoding UTF8
}

Write-Head '走查结束'
Write-Host "证据目录: $script:runDir"
Write-Host "汇总日志: $script:logPath"
Write-Host '请把该目录整体保留，用于写入 docs/windows-stage6-wp4.md。'
