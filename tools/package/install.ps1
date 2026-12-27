# Stage 6 WP4 A4: elevated install / upgrade of an owner-only test package.
#
# What it does, in this order:
#   1. refuse to run unelevated (persistent TIP registration writes HKLM);
#   2. verify every file against the package manifest (SHA-256);
#   3. close a running tray and mark the window as an intentional restart (U7),
#      so an upgrade suppresses automatic recovery and the old tray releases
#      its version directory;
#   4. ask a running Host for an orderly stop (upgrade), so Fcitx saves and no DLL
#      is replaced under a live process;
#   5. copy the package into C:\Program Files\Fcitx5 Fusion\<version>\ (one
#      directory per version, never a shared directory that an upgrade rewrites);
#   6. register the TIP from the new directory (reusing tools\register.ps1) and
#      require the DLL a desktop process resolves to be the installed one;
#   6a. report, read-only, any process still holding a FusionTsf.dll from another
#      version directory (R70);
#   7. create or update the per-user logon tasks (Host and tray; interactive
#      token, limited run level, no execution time limit, no second instance);
#   8. start the Host for the current interactive user and report its identity,
#      then start the tray from the new version directory;
#   9. remove older version directories that no process holds and that are not the
#      registered one.
#
# Nothing here modifies PATH, and nothing deletes a directory a process holds open.
#
# The per-user half of the COM registration belongs to the account this process
# runs as. An elevated install started under a *different* administrator account
# therefore sees that administrator's HKCU, not the signed-in user's. This script
# only reads that key and fails when it shadows the registration it just wrote: it
# never backs it up or deletes it, because another account cannot clean up a per-user
# key that is not its own. host-diagnostics.ps1 -Status reports it and points at the
# steps.
#
# Failures are self-describing: every phase sets $currentStep, and the catch prints
# "INSTALL FAILED at step '<x>': <message>" with the script position before exiting
# 1. With -TranscriptPath the whole run (including the phases that only run
# elevated) is written to that file by this script itself.
#
# -StaleTsfReportPath is optional. When provided, step 6a writes one UTF-8
# record per holder (no BOM, CRLF, no header): process name, PID, session ID,
# version directory, separated by tabs. Zero holders produce a zero-byte
# file. Registration guidance uses the same path plus .notice (one UTF-16LE
# line, no BOM). The wrapper combines both in a single message.
#
# Usage (elevated):
#   powershell -ExecutionPolicy Bypass -File install.ps1 [-PackageDir <dir>] [-NoStart] [-TranscriptPath <file>] [-StaleTsfReportPath <file>]
#   powershell -ExecutionPolicy Bypass -File install.ps1 -VerifyOnly   # read-only check

param(
  [string]$PackageDir = $PSScriptRoot,
  [switch]$NoStart,
  [switch]$VerifyOnly,
  [string]$TranscriptPath = '',
  [string]$StaleTsfReportPath = ''
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
. (Join-Path $PSScriptRoot 'host-state.ps1')

$taskName = 'FusionHost'
$trayTaskName = 'FusionTray'
$installRoot = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'Fcitx5 Fusion'
$currentStep = 'start'

function Write-Step([string]$message) { Write-Host "== $message" }

function Write-StaleTsfHolders {
  param($Stale, [string]$ReportPath, [string[]]$Guidance = @())

  $reportRow = "{0}`t{1}`t{2}`t{3}"
  [string[]]$rows = @(foreach ($holder in $Stale.Holders) {
    Write-Host ("  stale FusionTsf.dll: {0} (PID {1}, session {2}) -> {3}" -f
      $holder.ProcessName, $holder.Pid, $holder.SessionId, $holder.VersionDir)
    $reportRow -f $holder.ProcessName, $holder.Pid, $holder.SessionId, $holder.VersionDir
  })
  if ($ReportPath) {
    [IO.File]::WriteAllLines($ReportPath, $rows, [Text.UTF8Encoding]::new($false))
    try {
      [IO.File]::WriteAllText("$ReportPath.notice", ($Guidance -join ' '), [Text.UnicodeEncoding]::new($false,$false))
    } catch { Write-Warning 'Registration guidance is available in the install log only.' }
  }
}

# Keep the order and the postcondition together. Only x64 owns shared TSF
# state. Always repeat both steps so an interrupted installation is repairable.
function Install-FusionTipClasses([string]$Directory, [string]$Base = '') {
  $targets = [ordered]@{
    x86 = Join-Path $Directory 'bin32\FusionTsf.dll'
    x64 = Join-Path $Directory 'bin\FusionTsf.dll'
  }
  foreach ($arch in $targets.Keys) {
    $script:currentStep = "register-$arch"
    Write-Step $script:currentStep
    $registration = Invoke-PackageScript -ScriptPath (Join-Path $Directory 'tools\register.ps1') `
      -Parameters @{ DllPath = $targets[$arch]; Arch = $arch }
    if (!$registration.Ok) { throw "register-$arch failed: $($registration.Error)" }
  }
  foreach ($arch in $targets.Keys) {
    $script:currentStep = "registration-check-$arch"
    Write-Step $script:currentStep
    $roots = Get-FusionRegistrationRoots -Base $Base -Arch $arch
    $effective = Get-FusionEffectiveDll -Roots $roots
    Write-Host ("  {0}: HKLM={1}; HKCU={2}; effective={3} (from {4})" -f $arch,
      $effective.HklmDll, $(if ($effective.HkcuKey) { $effective.HkcuDll } else { 'none' }),
      $effective.EffectiveDll, $effective.Source)
    if ($effective.HklmDll -ne $targets[$arch]) {
      throw "registration-check-$arch failed: machine class must name $($targets[$arch])"
    }
    if ($effective.EffectiveDll -ne $targets[$arch]) {
      throw "registration-check-$arch failed: per-user COM class shadows the installed DLL. Left untouched. See fusion-controller docs/windows-daily-use.md#1-install-upgrade-uninstall"
    }
  }
}

function Get-UpgradeHost([switch]$LogIgnored) {
  $prefix = $installRoot.TrimEnd('\') + '\'
  foreach ($process in Get-FusionHostState) {
    if ($process.User -eq $user -and $process.SessionId -eq $sessionId -and
        $process.Path -and $process.Path.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) {
      $process
    } elseif ($LogIgnored) {
      $path = if ($process.Path) { $process.Path } else { '<unreadable>' }
      Write-Host "  left alone: Host pid=$($process.Id) path=$path"
    }
  }
}

function Test-UpgradeIntegrity($Id) { [FusionNative]::IntegrityLevel($Id) -eq 'medium' }

# Never inherit setup's elevated token. Only the old, limited logon task
# may launch the executable we actually stopped.
function Restore-UpgradeProcess($Name, $Before, $StopRequested, $Targets) {
  $deadline = (Get-Date).AddSeconds(10)
  $started = $false
  do {
    $live = @(if ($Name -eq $taskName) { Get-UpgradeHost }
              else { Get-FusionTrayState | Where-Object Verified })
    if ($live.Count) {
      foreach ($p in $live) { Write-Host "  $Name running: pid=$($p.Id) path=$($p.Path)" }
      if ($live.Count -ne 1 -or $Before.Path -ne $live[0].Path) { return $false }
      return (Test-UpgradeIntegrity $live[0].Id)
    }
    if (!$StopRequested -or $Targets -notcontains $Before.Id) { return $false }
    if (!$started) {
      $task = Get-ScheduledTask -TaskPath '\' -TaskName $Name -ErrorAction Stop
      $owner = $task.Principal.UserId
      if ($owner -notlike 'S-1-*') {
        $owner = ([Security.Principal.NTAccount]$owner).Translate([Security.Principal.SecurityIdentifier]).Value
      }
      if ($owner -ne [Security.Principal.WindowsIdentity]::GetCurrent().User.Value -or
          $task.Principal.LogonType -ne 'Interactive' -or $task.Principal.RunLevel -ne 'Limited' -or
          @($task.Actions).Count -ne 1 -or $task.Actions[0].Arguments -or
          $task.Actions[0].Execute.Trim('"') -ne $Before.Path) {
        throw "Cannot verify the previous $Name task"
      }
      # Task Scheduler can still report Running just after the process exits.
      if ($task.State -eq 'Ready') {
        Start-ScheduledTask -TaskPath '\' -TaskName $Name -ErrorAction Stop
        $started = $true
      }
    }
    Start-Sleep -Milliseconds 200
  } while ((Get-Date) -lt $deadline)
  return $false
}

function Restore-Upgrade {
  $result = 'idle'
  foreach ($name in $taskName, $trayTaskName) {
    try {
      if ($name -eq $taskName) {
        $before = $oldHosts
        $requested = $stop -and $stop.Signalled
        $targets = if ($stop) { $stop.Pids }
      } else {
        $before = $oldTrays
        $requested = $tray -and ($tray.Requested -or $tray.Forced)
        $targets = if ($tray) { $tray.Pids }
      }
      if (!$before.Count) { continue }
      if ($before.Count -ne 1 -or !(Restore-UpgradeProcess $name $before[0] $requested $targets)) {
        throw "Cannot confirm the previous $name"
      }
      if ($result -eq 'idle') { $result = 'running' }
    } catch {
      Write-Host "  $name recovery: $($_.Exception.Message)"
      $result = 'unknown'
    }
  }
  if ($currentStep -ne 'copy' -and $result -eq 'idle') { $result = 'unknown' }
  if (($stop -and !$stop.Exited) -or ($tray -and !$tray.Exited)) {
    # A process still handling a stop request can disappear after our check.
    $result = 'stop-unknown'
  }
  Write-Host "  upgrade recovery: $result"
  if ($StaleTsfReportPath) {
    [IO.File]::WriteAllText("$StaleTsfReportPath.recovery", $result, [Text.Encoding]::ASCII)
  }
}

$copyStarted = $false
$oldHosts = $oldTrays = @()
$stop = $tray = $null
$transcriptStarted = $false
if ($TranscriptPath) {
  try {
    $parent = Split-Path -Parent $TranscriptPath
    if ($parent -and -not (Test-Path -LiteralPath $parent)) {
      New-Item -ItemType Directory -Force $parent | Out-Null
    }
    Start-Transcript -Path $TranscriptPath -Force | Out-Null
    $transcriptStarted = $true
  } catch {
    # A logging failure must not block an install; the console still carries it.
    Write-Host "WARNING: cannot start the transcript at ${TranscriptPath}: $($_.Exception.Message)" -ForegroundColor Yellow
  }
}

try {
  if (-not $VerifyOnly -and -not (Test-FusionElevated)) {
    Write-Host 'This script must run elevated: persistent TIP registration writes HKLM (R9).' -ForegroundColor Red
    exit 2
  }

  $currentStep = 'manifest'
  $manifestPath = Join-Path $PackageDir 'package.json'
  if (-not (Test-Path -LiteralPath $manifestPath)) {
    throw ("No package.json in the -PackageDir value received: '{0}'. Pass the extracted package directory (the one that contains bin\, data\, lib\ and package.json)." -f $PackageDir)
  }
  $manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
  $version = $manifest.version
  if ($version -notmatch '^[0-9A-Za-z][0-9A-Za-z.+-]*$') { throw "Refusing unexpected version identifier: $version" }
  $versionDir = Join-Path $installRoot $version
  $hostExe = Join-Path $versionDir 'bin\FusionHost.exe'
  $tsfDll = Join-Path $versionDir 'bin\FusionTsf.dll'

  $user = [System.Security.Principal.WindowsIdentity]::GetCurrent().Name
  $sessionId = (Get-Process -Id $PID).SessionId
  Write-Host "Package:  $($manifest.package) $version"
  Write-Host "Source:   $($manifest.sourceCommit)$(if ($manifest.sourceDirty) { ' (DIRTY WORKING TREE)' } else { '' })"
  Write-Host "Runtime:  $($manifest.runtime.identity)"
  Write-Host "Target:   $versionDir"
  Write-Host "Task user: $user (session $sessionId, interactive, limited run level)"
  Write-Host "HKCU user: $user (the per-user COM class is read here and never written; an elevated run under a different administrator account sees that account's HKCU, not the signed-in user's)"

  $currentStep = 'verify'
  Write-Step 'verifying package integrity'
  $bad = @()
  $entries = @($manifest.files)
  foreach ($required in 'bin/FusionTsf.dll','bin32/FusionTsf.dll') {
    if ($entries.path -notcontains $required) { throw "Missing manifest entry: $required" }
  }
  foreach ($entry in $entries) {
    $path = Join-Path $PackageDir ($entry.path -replace '/', '\')
    if (-not (Test-Path -LiteralPath $path)) { $bad += "$($entry.path) (missing)"; continue }
    $hash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
    if ($hash -ne $entry.sha256) { $bad += "$($entry.path) (sha256 mismatch)" }
  }
  if ($bad.Count -gt 0) {
    # Thrown, not exited: every failure then leaves through the one catch below and
    # is reported as "INSTALL FAILED at step 'verify'", so a failure always names
    # its own step.
    throw ("Package integrity check failed:`n  {0}" -f ($bad -join "`n  "))
  }
  Write-Host "  $($entries.Count) files verified"

  if ($VerifyOnly) {
    Write-Host "Package verified: $($entries.Count) files match the manifest. Nothing was installed."
    exit 0
  }

  # U7: close a running tray before the Host stops, and mark the window as an
  # intentional restart. This prevents recovery racing the upgrade and
  # releases the old version directory.
  $currentStep = 'tray'
  Write-Step 'closing a running Fusion tray'
  $oldTrays = @(Get-FusionTrayState | Where-Object Verified)
  $tray = Stop-FusionTray -TimeoutMs 5000
  if ($tray.Found) {
    Write-Host ("  pid(s) {0}: asked={1} exited={2} after {3} ms{4}" -f ($tray.Pids -join ','),
      $tray.Requested, $tray.Exited, $tray.WaitedMs, $(if ($tray.Forced) { ' (forced)' } else { '' }))
  } else {
    Write-Host '  no tray running'
  }
  if (@($tray.Untouched).Count -gt 0) {
    # Not this user's tray, this session's, or the product's: reported, never signalled.
    Write-Host ("  left alone (identity not verified): pid(s) {0}" -f ($tray.Untouched -join ',')) -ForegroundColor Yellow
  }
  if (-not $tray.Exited) {
    foreach ($p in $oldTrays) { Write-Host "  tray stop target: pid=$($p.Id) path=$($p.Path)" }
    throw 'a running Fusion tray did not exit; use its Exit command and re-run the installer'
  }
  $restartMarker = Start-FusionRestartMarker
  Write-Host "  restart marker: $restartMarker"

  $currentStep = 'stop'
  Write-Step 'asking a running Host for an orderly stop'
  $oldHosts = @(Get-UpgradeHost -LogIgnored)
  # An empty PID filter means all processes, so never pass one.
  if ($oldHosts.Count) {
    $stop = Stop-FusionHostOrderly -InstallRoot ($installRoot.TrimEnd('\') + '\') -Pids $oldHosts.Id
  }
  if ($stop -and $stop.Found) {
    Write-Host "  Host pid(s) $($stop.Pids -join ','); stop event $($stop.EventName)"
    Write-Host "  signalled=$($stop.Signalled) exited=$($stop.Exited) after $($stop.WaitedMs) ms"
    if ($stop.Error) { Write-Host "  $($stop.Error)" -ForegroundColor Yellow }
    if (-not $stop.Exited) {
      foreach ($p in $oldHosts) { Write-Host "  Host stop target: pid=$($p.Id) path=$($p.Path)" }
      throw 'the running Host did not stop within the bound; refusing to replace its files (stop it from its own console and re-run the installer)'
    }
  } else {
    Write-Host '  no running Host'
  }

  $currentStep = 'copy'
  Write-Step "installing files into $versionDir"
  New-Item -ItemType Directory -Force $versionDir | Out-Null
  $copy = Copy-FusionPackageFiles -PackageDir $PackageDir -VersionDir $versionDir -Entries $entries -CopyStarted ([ref]$copyStarted)
  if ($copy.Failure) { throw $copy.Failure }
  Write-Host ("  {0} copied, {1} unchanged (identical SHA-256); {2} files present" -f
    $copy.Copied, $copy.Skipped, $copy.Files)

  $currentStep = 'register'
  Install-FusionTipClasses $versionDir
  $effective = Get-FusionEffectiveDll

  $currentStep = 'registration-cleanup'
  $guidance = @(Invoke-FusionRegistrationCleanup -Installed $tsfDll -Effective $effective.EffectiveDll)
  foreach ($message in $guidance) { Write-Host "  WARNING: $message" -ForegroundColor Yellow }
  Write-Host 'Machine registration is shared. Other accounts may need their own check.'

  # R70: report applications that still hold an older FusionTsf.dll. The detector is
  # read-only and uses the same process/module inventory as step 9; nothing here
  # stops, signals or changes a process, and nothing is written to the registry.
  $currentStep = 'stale-dll-notice'
  $stale = Get-FusionStaleTsfHolders -CurrentVersionDir $versionDir
  Write-StaleTsfHolders -Stale $stale -ReportPath $StaleTsfReportPath -Guidance $guidance

  $currentStep = 'task'
  Write-Step "creating or updating the logon task '$taskName'"
  $action = New-ScheduledTaskAction -Execute $hostExe -WorkingDirectory $versionDir
  $trigger = New-ScheduledTaskTrigger -AtLogOn -User $user
  # R34: a cancelled logoff/restart/shutdown ends the Host, and the logon trigger
  # cannot help because the session never ended. The shared helper builds the
  # User32 1077/1073 event trigger that starts the Host again; the tray task below
  # uses the same one for the same reason.
  $eventTrigger = New-FusionSessionEndCancelledTrigger
  # Interactive token + limited run level: the Host always runs as the logged-on
  # user at Medium integrity, never elevated. HostClaim, not the task, remains the
  # authority for "one Host per user x session", so IgnoreNew only avoids a queue of
  # pointless starts.
  $principal = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Limited
  # Task Scheduler levels 4-6 are Normal. Its default (7) is BelowNormal.
  $hostPriority = 5
  $settings = New-ScheduledTaskSettingsSet -Priority $hostPriority -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries `
    -ExecutionTimeLimit ([TimeSpan]::Zero) -MultipleInstances IgnoreNew -StartWhenAvailable:$false
  Register-ScheduledTask -TaskName $taskName -Action $action -Trigger @($trigger, $eventTrigger) `
    -Principal $principal -Settings $settings -Force | Out-Null
  $task = Get-FusionScheduledTask
  if (-not $task) { throw "the task '$taskName' was registered but cannot be read back" }
  Write-Host "  execute=$($task.Execute) args='$($task.Arguments)' user=$($task.UserId) logon=$($task.LogonType) runLevel=$($task.RunLevel) instances=$($task.Instances) timeLimit=$($task.TimeLimit) priority=$($task.Priority)"
  Write-Host "  triggers=$($task.Triggers) count=$($task.TriggerCount)"
  if ($task.Priority -ne $hostPriority) {
    throw "the task '$taskName' was registered with priority '$($task.Priority)', expected $hostPriority"
  }
  if ($task.EventSubscription -notmatch '1077' -or $task.EventSubscription -notmatch '1073') {
    throw "the task was registered without the User32 1077/1073 event trigger (subscription: '$($task.EventSubscription)')"
  }

  # U7: the tray has its own task, deliberately not a second action on the Host
  # task. A task instance stays alive while any of its actions runs, so a
  # long-lived tray action would keep 'FusionHost' in the Running state and
  # Start-ScheduledTask (MultipleInstances=IgnoreNew, used by restart-host.ps1)
  # would be ignored - a manual restart would silently do nothing.
  $currentStep = 'traytask'
  Write-Step "creating or updating the logon task '$trayTaskName'"
  $trayExe = Join-Path $versionDir 'bin\FusionTray.exe'
  if (-not (Test-Path -LiteralPath $trayExe)) {
    throw "the package does not contain bin\FusionTray.exe ($trayExe)"
  }
  $trayAction = New-ScheduledTaskAction -Execute $trayExe -WorkingDirectory $versionDir
  $trayTrigger = New-ScheduledTaskTrigger -AtLogOn -User $user
  # The tray exits when the session really ends, so a cancelled logoff/restart leaves
  # no tray behind either. Same established mechanism as the Host (R34): the shared
  # User32 1077/1073 trigger starts it again. The single-instance mutex makes a
  # redundant start harmless.
  $trayEventTrigger = New-FusionSessionEndCancelledTrigger
  $trayPrincipal = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Limited
  $traySettings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries `
    -ExecutionTimeLimit ([TimeSpan]::Zero) -MultipleInstances IgnoreNew -StartWhenAvailable:$false
  Register-ScheduledTask -TaskName $trayTaskName -Action $trayAction -Trigger @($trayTrigger, $trayEventTrigger) `
    -Principal $trayPrincipal -Settings $traySettings -Force | Out-Null
  $trayTask = Get-FusionScheduledTaskByName -TaskName $trayTaskName
  if (-not $trayTask) { throw "the task '$trayTaskName' was registered but cannot be read back" }
  Write-Host "  execute=$($trayTask.Execute) user=$($trayTask.UserId) logon=$($trayTask.LogonType) runLevel=$($trayTask.RunLevel) instances=$($trayTask.Instances) triggers=$($trayTask.Triggers)"
  if ($trayTask.EventSubscription -notmatch '1077' -or $trayTask.EventSubscription -notmatch '1073') {
    throw "the tray task was registered without the User32 1077/1073 cancellation trigger (subscription: '$($trayTask.EventSubscription)')"
  }

  $currentStep = 'shortcut'
  Write-Step 'creating the Start Menu shortcut for the manual restart tool'
  $restartScript = Join-Path $versionDir 'restart-host.ps1'
  if (-not (Test-Path -LiteralPath $restartScript)) {
    throw "the package does not contain restart-host.ps1 ($restartScript)"
  }
  $startMenu = Join-Path ([Environment]::GetFolderPath('Programs')) 'Fusion'
  New-Item -ItemType Directory -Force $startMenu | Out-Null
  $links = Get-FusionShortcuts $startMenu
  $shortcutPath = $links.Restart
  $powershellExe = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
  $shell = New-Object -ComObject WScript.Shell
  $shortcut = $shell.CreateShortcut($shortcutPath)
  $shortcut.TargetPath = $powershellExe
  $shortcut.Arguments = "-NoProfile -ExecutionPolicy Bypass -File `"$restartScript`" -Pause"
  $shortcut.WorkingDirectory = $versionDir
  $shortcut.IconLocation = "$powershellExe,0"
  $shortcut.Description = 'Restart the Fusion Host for this user and session'
  $shortcut.Save()
  Write-Host "  $shortcutPath"
  Write-Host "  -> $powershellExe $($shortcut.Arguments)"

  $currentStep = 'settings-shortcut'
  Write-Step 'creating the Start Menu shortcut for Fusion Settings'
  # The WinUI settings client ships in its own folder: it carries the .NET and Windows App
  # SDK runtimes, which must not be mixed with the Host's DLLs in bin\.
  $settingsExe = Join-Path $versionDir 'bin\settings\FusionSettings.exe'
  if (-not (Test-Path -LiteralPath $settingsExe)) {
    throw "the package does not contain bin\settings\FusionSettings.exe ($settingsExe)"
  }
  $settingsShortcutPath = $links.Settings
  $settingsShortcut = $shell.CreateShortcut($settingsShortcutPath)
  $settingsShortcut.TargetPath = $settingsExe
  $settingsShortcut.Arguments = ''
  $settingsShortcut.WorkingDirectory = $versionDir
  $settingsShortcut.IconLocation = "$settingsExe,0"
  $settingsShortcut.Description = 'Configure Pinyin and Shuangpin through FusionHost'
  $settingsShortcut.Save()
  Remove-FusionShortcuts $startMenu -LegacyOnly
  Write-Host "  $settingsShortcutPath"
  Write-Host "  -> $settingsExe"

  $currentStep = 'start'
  if ($NoStart) {
    Write-Step 'not starting the Host (-NoStart)'
  } else {
    Write-Step 'starting the Host for the current interactive user'
    Start-ScheduledTask -TaskName $taskName
    $deadline = (Get-Date).AddSeconds(25)
    $started = @()
    while ((Get-Date) -lt $deadline) {
      $started = @(Get-FusionHostState | Where-Object { $_.Path -and $_.Path.StartsWith($versionDir, [StringComparison]::OrdinalIgnoreCase) })
      if ($started.Count -gt 0) { break }
      Start-Sleep -Milliseconds 250
    }
    if ($started.Count -eq 0) {
      $lastResult = Get-FusionScheduledTask
      throw ("the Host did not start within 25 s (files are installed and the task exists; task last result: {0})" -f
        $(if ($lastResult) { $lastResult.LastResult } else { 'task not readable' }))
    }
    foreach ($process in $started) {
      Write-Host "  pid=$($process.Id) session=$($process.SessionId) user=$($process.User) integrity=$($process.Integrity)"
      Write-Host "  path=$($process.Path)"
    }
    if ($started[0].Integrity -ne 'medium') {
      Write-Host "  WARNING: expected Medium integrity, got $($started[0].Integrity)" -ForegroundColor Yellow
    }
  }

  # U7: start the tray after the Host, so its first observation is a running
  # Host and it never reports a baseline absence as an exit.
  $currentStep = 'traystart'
  if ($NoStart) {
    Write-Step 'not starting the Fusion tray (-NoStart)'
  } else {
    Write-Step 'starting the Fusion tray'
    Start-ScheduledTask -TaskName $trayTaskName
    $deadline = (Get-Date).AddSeconds(10)
    # Only a verified tray counts: this is the same scoped inventory the stop phase
    # and the wait loop use, so an unrelated same-named process cannot make the
    # single-instance check pass or fail.
    while ((Get-Date) -lt $deadline -and
      @(Get-FusionTrayState | Where-Object { $_.Verified }).Count -eq 0) { Start-Sleep -Milliseconds 200 }
    $trays = @(Get-FusionTrayState | Where-Object { $_.Verified })
    if ($trays.Count -eq 0) {
      Write-Host '  WARNING: the tray did not start; start the FusionTray task manually' -ForegroundColor Yellow
    } elseif ($trays.Count -gt 1) {
      throw ("{0} tray processes are running; the single-instance rule failed" -f $trays.Count)
    } else {
      Write-Host "  pid=$($trays[0].Id) path=$($trays[0].Path)"
    }
  }

  $currentStep = 'cleanup'
  Write-Step 'removing older version directories that are not in use'
  $registered = foreach ($arch in 'x86','x64') {
    Get-FusionRegisteredDll -Roots (Get-FusionRegistrationRoots -Arch $arch)
  }
  # One fresh snapshot for this cleanup pass, taken only if a directory can be removed.
  $cleanupInventory = $null
  foreach ($directory in @(Get-ChildItem -LiteralPath $installRoot -Directory)) {
    if ($directory.FullName -eq $versionDir) { continue }
    if ($registered | Where-Object { $_ -and $_.StartsWith(($directory.FullName + '\'), [StringComparison]::OrdinalIgnoreCase) }) {
      Write-Host "  kept $($directory.Name): still the registered directory"
      continue
    }
    if ($null -eq $cleanupInventory) { $cleanupInventory = Get-FusionLoadedModuleInventory }
    $inUse = Test-DirectoryInUse -Path $directory.FullName -Inventory $cleanupInventory -BeforeRemoval
    if ($inUse.InUse) {
      Write-Host ("  kept {0}: in use by {1}" -f $directory.Name, $(if ($inUse.Names.Count) { $inUse.Names -join ', ' } else { 'TIP file unavailable for exclusive access' })) -ForegroundColor Yellow
      continue
    }
    try {
      Remove-Item -LiteralPath $directory.FullName -Recurse -Force -ErrorAction Stop
      Write-Host "  removed $($directory.Name)"
    } catch {
      Write-Host "  kept $($directory.Name): $($_.Exception.Message.Trim())" -ForegroundColor Yellow
    }
  }

  Write-Host ''
  Write-Host "Installed $version. User data (%APPDATA%\Fcitx5) was not touched."
  exit 0
} catch {
  $failure = $_
  Write-Host ''
  Write-Host ("INSTALL FAILED at step '{0}': {1}" -f $currentStep, $failure.Exception.Message) -ForegroundColor Red
  if ($failure.InvocationInfo) { Write-Host $failure.InvocationInfo.PositionMessage -ForegroundColor Red }
  if (!$copyStarted -and $currentStep -in 'tray','stop','copy') {
    try { Restore-Upgrade } catch { Write-Host "  recovery unconfirmed: $($_.Exception.Message)" }
  }
  exit 1
} finally {
  # The restart marker covers this run only; a stale one must never silence a
  # later real Host exit.
  try { Clear-FusionRestartMarker } catch { }
  if ($transcriptStarted) {
    try { Stop-Transcript | Out-Null } catch { }
  }
}
