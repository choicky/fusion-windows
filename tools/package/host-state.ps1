# Stage 6 WP4 shared helpers for install.ps1 / uninstall.ps1 / verify-wp4.ps1.
#
# Everything here is read-only except two lifecycle helpers: Stop-FusionHostOrderly
# asks a running Host for an *orderly* stop through the product's own named stop
# event, and Stop-FusionTray asks the tray to exit through its window, force-stopping
# only a verified tray that does not answer. Both act only on processes whose user,
# session and product path this file has verified. The per-user COM class is only
# ever read here: a stale one is reported, never removed (the R57 cleanup was retired
# 2026-12-06 because HKCU belongs to the account that has it). Nothing here writes
# user data.

Set-StrictMode -Version 2.0

if (-not ('FusionNative' -as [type])) {
  Add-Type -Namespace '' -Name 'FusionNative' -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError = true, CharSet = System.Runtime.InteropServices.CharSet.Unicode)]
public static extern System.IntPtr OpenEventW(uint access, bool inherit, string name);
[System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError = true)]
public static extern bool SetEvent(System.IntPtr handle);
[System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError = true)]
public static extern bool CloseHandle(System.IntPtr handle);
[System.Runtime.InteropServices.DllImport("advapi32.dll", SetLastError = true)]
public static extern bool OpenProcessToken(System.IntPtr process, uint access, out System.IntPtr token);
[System.Runtime.InteropServices.DllImport("advapi32.dll", SetLastError = true)]
public static extern bool GetTokenInformation(System.IntPtr token, int infoClass, System.IntPtr info, int length, out int returned);
[System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError = true)]
public static extern System.IntPtr OpenProcess(uint access, bool inherit, int processId);
[System.Runtime.InteropServices.DllImport("user32.dll", SetLastError = true)]
public static extern bool PostMessageW(System.IntPtr window, uint message, System.IntPtr wparam, System.IntPtr lparam);
[System.Runtime.InteropServices.DllImport("advapi32.dll")]
public static extern System.IntPtr GetSidSubAuthority(System.IntPtr sid, uint index);
[System.Runtime.InteropServices.DllImport("advapi32.dll")]
public static extern System.IntPtr GetSidSubAuthorityCount(System.IntPtr sid);
[System.Runtime.InteropServices.DllImport("user32.dll", SetLastError = true)]
public static extern uint GetWindowThreadProcessId(System.IntPtr window, out uint processId);
[System.Runtime.InteropServices.DllImport("user32.dll", SetLastError = true, CharSet = System.Runtime.InteropServices.CharSet.Unicode)]
public static extern int GetClassNameW(System.IntPtr window, System.Text.StringBuilder name, int size);
public delegate bool EnumWindowsProc(System.IntPtr window, System.IntPtr lparam);
[System.Runtime.InteropServices.DllImport("user32.dll", SetLastError = true)]
public static extern bool EnumWindows(EnumWindowsProc callback, System.IntPtr lparam);

// The tray window that belongs to one of `pids`, or IntPtr.Zero. FindWindow alone
// is not enough: it returns the first window of that class, which may belong to a
// process this script must not signal. Ownership is read per window instead.
public static System.IntPtr FindTrayWindow(int[] pids) {
  System.IntPtr found = System.IntPtr.Zero;
  EnumWindows(delegate(System.IntPtr window, System.IntPtr lparam) {
    uint pid;
    GetWindowThreadProcessId(window, out pid);
    if (System.Array.IndexOf(pids, (int)pid) < 0) { return true; }
    var name = new System.Text.StringBuilder(64);
    GetClassNameW(window, name, 64);
    if (string.Equals(name.ToString(), "FusionTrayWindow", System.StringComparison.Ordinal)) {
      found = window;
      return false;
    }
    return true;
  }, System.IntPtr.Zero);
  return found;
}

public static string IntegrityLevel(int processId) {
  System.IntPtr process = OpenProcess(0x1000, false, processId); // PROCESS_QUERY_LIMITED_INFORMATION
  if (process == System.IntPtr.Zero) { return "unknown"; }
  System.IntPtr token = System.IntPtr.Zero;
  try {
    if (!OpenProcessToken(process, 0x0008, out token)) { return "unknown"; }
    int size = 0;
    GetTokenInformation(token, 25, System.IntPtr.Zero, 0, out size); // TokenIntegrityLevel
    if (size <= 0) { return "unknown"; }
    System.IntPtr buffer = System.Runtime.InteropServices.Marshal.AllocHGlobal(size);
    try {
      int returned = 0;
      if (!GetTokenInformation(token, 25, buffer, size, out returned)) { return "unknown"; }
      System.IntPtr sid = System.Runtime.InteropServices.Marshal.ReadIntPtr(buffer);
      System.IntPtr countPointer = GetSidSubAuthorityCount(sid);
      byte count = System.Runtime.InteropServices.Marshal.ReadByte(countPointer);
      System.IntPtr ridPointer = GetSidSubAuthority(sid, (uint)(count - 1));
      int rid = System.Runtime.InteropServices.Marshal.ReadInt32(ridPointer);
      switch (rid) {
        case 0x0000: return "untrusted";
        case 0x1000: return "low";
        case 0x2000: return "medium";
        case 0x2100: return "medium-plus";
        case 0x3000: return "high";
        case 0x4000: return "system";
        case 0x5000: return "protected";
        default: return "0x" + rid.ToString("X");
      }
    } finally { System.Runtime.InteropServices.Marshal.FreeHGlobal(buffer); }
  } finally {
    if (token != System.IntPtr.Zero) { CloseHandle(token); }
    CloseHandle(process);
  }
}
'@
}

# The stop-event name the product Host creates: per user SID x session, in Local\.
# The elevated scripts compute it from their own token, which under UAC is the same
# user and session as the Host they must stop.
function Get-FusionStopEventName {
  $sid = [System.Security.Principal.WindowsIdentity]::GetCurrent().User.Value
  $session = (Get-Process -Id $PID).SessionId
  return "Local\FusionHost-stop-$sid-$session"
}

function Test-FusionElevated {
  $identity = [System.Security.Principal.WindowsIdentity]::GetCurrent()
  $principal = New-Object System.Security.Principal.WindowsPrincipal($identity)
  return $principal.IsInRole([System.Security.Principal.WindowsBuiltInRole]::Administrator)
}

# Running Hosts, with the identity the evidence record needs: path, user, session
# and integrity level.
function Get-FusionHostState {
  $result = @()
  foreach ($process in @(Get-Process -Name FusionHost -ErrorAction SilentlyContinue)) {
    $path = $null
    try { $path = $process.Path } catch { }
    $owner = ''
    try {
      $cim = Get-CimInstance Win32_Process -Filter "ProcessId=$($process.Id)" -ErrorAction Stop
      if ($cim) {
        $who = Invoke-CimMethod -InputObject $cim -MethodName GetOwner -ErrorAction Stop
        if ($who -and $who.User) { $owner = "$($who.Domain)\$($who.User)" }
      }
    } catch { }
    # StartTime throws for a process that exited between the enumeration and here
    # (and for a protected one); it is evidence, not a reason to fail the caller.
    $started = $null
    try { $started = $process.StartTime } catch { }
    $result += [pscustomobject]@{
      Id        = $process.Id
      Path      = $path
      User      = $owner
      SessionId = $process.SessionId
      Integrity = [FusionNative]::IntegrityLevel($process.Id)
      StartTime = $started
    }
  }
  return $result
}

# The TSF identifiers are defined once in src/tsf/guids.hpp
# (CLSID_FusionTsfTextService, GUID_FusionTsfProfile). This is the one PowerShell
# copy; every script that dot-sources host-state.ps1 uses it instead of repeating
# the literals.
function Get-FusionTsfIdentity {
  return [pscustomobject]@{
    Clsid   = '{8B7C4A90-5E2D-4B1F-9A31-6C0F42D1E7A4}'
    Profile = '{D4A1F6B2-3C58-4E77-8A90-1B5D9C06E4F1}'
  }
}

# The registry roots the registration helpers read. Without -Base they are the real
# machine/user locations. With -Base (a test-only scratch root, for example
# HKCU:\Software\FusionTest\<run-id>) every helper can be pointed at that root, so a
# test never reads or writes the real CLSID key, HKLM or CTF\TIP.
function Get-FusionRegistrationRoots {
  param([string]$Base = '')
  if ($Base) {
    return @{
      HklmClasses = Join-Path $Base 'machine\Classes'
      HkcuClasses = Join-Path $Base 'user\Classes'
      HklmTip     = Join-Path $Base 'machine\CTF\TIP'
      HkcuTip     = Join-Path $Base 'user\CTF\TIP'
    }
  }
  return @{
    HklmClasses = 'HKLM:\SOFTWARE\Classes'
    HkcuClasses = 'HKCU:\SOFTWARE\Classes'
    HklmTip     = 'HKLM:\SOFTWARE\Microsoft\CTF\TIP'
    HkcuTip     = 'HKCU:\SOFTWARE\Microsoft\CTF\TIP'
  }
}

# Registration inventory (same keys tools/tsf/check-state.ps1 inspects), as data.
function Get-FusionRegistrationState {
  param([hashtable]$Roots)
  if (-not $Roots) { $Roots = Get-FusionRegistrationRoots }
  $identity = Get-FusionTsfIdentity
  $clsid = $identity.Clsid
  $profile = $identity.Profile
  $result = @()
  foreach ($entry in @(
      @{ Hive = 'HKLM'; Classes = $Roots.HklmClasses; Tip = $Roots.HklmTip },
      @{ Hive = 'HKCU'; Classes = $Roots.HkcuClasses; Tip = $Roots.HkcuTip })) {
    $com = Join-Path (Join-Path $entry.Classes "CLSID\$clsid") 'InprocServer32'
    $tip = Join-Path $entry.Tip $clsid
    $dll = $null
    if (Test-Path -LiteralPath $com) { $dll = (Get-Item -LiteralPath $com).GetValue('') }
    $languages = @()
    if (Test-Path -LiteralPath "$tip\LanguageProfile") {
      foreach ($language in Get-ChildItem -LiteralPath "$tip\LanguageProfile") {
        $languages += [pscustomobject]@{
          Language = $language.PSChildName
          Profile  = Test-Path -LiteralPath (Join-Path $language.PSPath $profile)
        }
      }
    }
    $result += [pscustomobject]@{
      Hive      = $entry.Hive
      ComKey    = Test-Path -LiteralPath $com
      Dll       = $dll
      DllExists = if ($dll) { Test-Path -LiteralPath $dll } else { $false }
      TipKey    = Test-Path -LiteralPath $tip
      Category  = Test-Path -LiteralPath "$tip\Category"
      Languages = $languages
    }
  }
  return $result
}

function Get-FusionScheduledTask {
  return Get-FusionScheduledTaskByName -TaskName 'FusionHost'
}

# The same inventory for any task name. U7 adds a second per-user task
# ('FusionTray'); keeping one reader means the two tasks are reported with the
# same fields.
function Get-FusionScheduledTaskByName {
  param([string]$TaskName = 'FusionHost')
  $task = Get-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue
  if (-not $task) { return $null }
  $info = Get-ScheduledTaskInfo -TaskName $TaskName -ErrorAction SilentlyContinue
  # A task with no trigger yields $null here, and @($null) is a one-element array of
  # null: filter it out before reading CimClass (StrictMode would throw). The product
  # task always has triggers; the WP7 restart tool also reads tasks registered by hand.
  $triggers = @($task.Triggers | Where-Object { $null -ne $_ })
  return [pscustomobject]@{
    TaskName  = $task.TaskName
    State     = [string]$task.State
    Execute   = ($task.Actions | ForEach-Object { $_.Execute }) -join ';'
    Arguments = ($task.Actions | ForEach-Object { $_.Arguments }) -join ';'
    UserId    = $task.Principal.UserId
    GroupId   = $task.Principal.GroupId
    LogonType = [string]$task.Principal.LogonType
    RunLevel  = [string]$task.Principal.RunLevel
    Instances = [string]$task.Settings.MultipleInstances
    TimeLimit = [string]$task.Settings.ExecutionTimeLimit
    TriggerCount = $triggers.Count
    Triggers  = ($triggers | ForEach-Object {
        $_.CimClass.CimClassName -replace '^MSFT_Task', '' -replace 'Trigger$', ''
      }) -join ';'
    # The R34 event trigger's XPath, so a run can record that it exists and what it
    # selects (empty when the task has no event trigger).
    EventSubscription = (@($triggers |
          Where-Object { $_.CimClass.CimClassName -eq 'MSFT_TaskEventTrigger' } |
          ForEach-Object { $_.Subscription }) -join ';')
    LastResult = if ($info) { $info.LastTaskResult } else { $null }
  }
}

# The session-end cancellation trigger both per-user tasks share (R34). Windows
# writes User32 1077 when a *logoff* is cancelled and 1073 when a *restart or
# shutdown* is cancelled; neither is written when the attempt completes (measured
# 2026-10-18 and 2026-10-19), so an event trigger on both starts the process again
# when the session does not actually end. Scoped to this user's SID; delayed so the
# previous instance has released its claim (the Host's bounded orderly shutdown is
# 4 s) before a new one starts.
#
# The SID is an attribute of System/Security, not of System: `@UserID=` on System
# matches nothing (found in review; the query below is proven against records
# 104140, 104461 and 104462, and against the completed restart of 2026-10-19
# 11:24, which it does not match).
function New-FusionSessionEndCancelledTrigger {
  param([int]$DelaySeconds = 10)
  $sid = [System.Security.Principal.WindowsIdentity]::GetCurrent().User.Value
  $xpath = "*[System[Provider[@Name='User32'] and (EventID=1077 or EventID=1073) and Security[@UserID='$sid']]]"
  # The QueryList must be well-formed XML: closing </Query> is required (a missing
  # one is tolerated by Get-WinEvent but rejected when the task is registered.)
  $subscription = "<QueryList><Query Id=`"0`" Path=`"System`"><Select Path=`"System`">$xpath</Select></Query></QueryList>"
  # Validate the query before it goes into a trigger: a bad XPath would only show
  # up as a trigger that never fires. EventLogReader takes the XPath and returns
  # $null when nothing matches (a valid answer); the QueryList form the trigger
  # actually uses is then checked against the same log whenever at least one event
  # exists.
  $firstEvent = $null
  try {
    $query = New-Object System.Diagnostics.Eventing.Reader.EventLogQuery('System',
      [System.Diagnostics.Eventing.Reader.PathType]::LogName, $xpath)
    $reader = New-Object System.Diagnostics.Eventing.Reader.EventLogReader($query)
    $firstEvent = $reader.ReadEvent()
    $reader.Dispose()
  } catch {
    throw ("the session-end cancellation query is not valid: {0}`n  {1}" -f $_.Exception.Message, $subscription)
  }
  if ($null -ne $firstEvent) {
    try {
      $null = Get-WinEvent -FilterXml $subscription -MaxEvents 1 -ErrorAction Stop
    } catch {
      throw ("the session-end cancellation query was rejected in its QueryList form: {0}`n  {1}" -f
        $_.Exception.Message, $subscription)
    }
  }
  $eventClass = Get-CimClass -Namespace ROOT/Microsoft/Windows/TaskScheduler -ClassName MSFT_TaskEventTrigger
  $eventTrigger = New-CimInstance -CimClass $eventClass -ClientOnly
  $eventTrigger.Enabled = $true
  $eventTrigger.Subscription = $subscription
  $eventTrigger.Delay = "PT${DelaySeconds}S"
  return $eventTrigger
}

# The DLL the machine-wide (HKLM) COM registration points at, or $null.
# `(Get-FusionRegistrationState | Where-Object {...}).Dll` is a trap under
# Set-StrictMode -Version 2.0: when the filter matches nothing the pipeline yields
# $null and the property read throws "cannot be found on this object". Every caller
# that needs this value goes through here instead.
function Get-FusionRegisteredDll {
  param([hashtable]$Roots)
  $entries = @(Get-FusionRegistrationState -Roots $Roots | Where-Object { $_.Hive -eq 'HKLM' })
  if ($entries.Count -eq 0) { return $null }
  $dll = $entries[0].Dll
  if ([string]::IsNullOrEmpty($dll)) { return $null }
  return [string]$dll
}

# The DLL a normal desktop process resolves for our CLSID, and which hive supplied
# it. Windows COM resolves a per-user class (HKCU\Software\Classes) before the
# machine class for desktop processes; an AppContainer (the taskbar search box)
# uses the machine class. So a per-user key that points elsewhere shadows HKLM for
# every normal application even though the HKLM registration is correct.
function Get-FusionEffectiveDll {
  param([hashtable]$Roots)
  if (-not $Roots) { $Roots = Get-FusionRegistrationRoots }
  $identity = Get-FusionTsfIdentity
  $state = @(Get-FusionRegistrationState -Roots $Roots)
  $hklm = @($state | Where-Object { $_.Hive -eq 'HKLM' })
  $hkcu = @($state | Where-Object { $_.Hive -eq 'HKCU' })
  $hklmKey = ($hklm.Count -gt 0 -and $hklm[0].ComKey)
  $hkcuKey = ($hkcu.Count -gt 0 -and $hkcu[0].ComKey)
  $hklmDll = if ($hklmKey -and -not [string]::IsNullOrEmpty($hklm[0].Dll)) { [string]$hklm[0].Dll } else { $null }
  $hkcuDll = if ($hkcuKey -and -not [string]::IsNullOrEmpty($hkcu[0].Dll)) { [string]$hkcu[0].Dll } else { $null }
  $source = if ($hkcuKey) { 'HKCU' } elseif ($hklmKey) { 'HKLM' } else { 'none' }
  $effective = if ($hkcuKey) { $hkcuDll } elseif ($hklmKey) { $hklmDll } else { $null }
  return [pscustomobject]@{
    Clsid        = $identity.Clsid
    HklmKey      = $hklmKey
    HklmDll      = $hklmDll
    HkcuKey      = $hkcuKey
    HkcuDll      = $hkcuDll
    EffectiveDll = $effective
    Source       = $source
  }
}

# A stale per-user COM override: our CLSID has a per-user class whose DLL is not
# the machine (product) DLL. A per-user class equal to the machine DLL is not
# stale - it shadows it with the same value and there is nothing to clean up.
# Read-only by design: the product never writes a per-user class (src/tsf/register.cpp
# writes HKLM only), so only the signed-in user can remove one that an old or
# development build left behind.
function Test-FusionStaleUserComOverride {
  param([hashtable]$Roots, $Effective)
  if (-not $Effective) { $Effective = Get-FusionEffectiveDll -Roots $Roots }
  if (-not $Effective.HkcuKey) { return $false }
  return ([string]$Effective.HkcuDll -ne [string]$Effective.HklmDll)
}

# The display lines host-diagnostics.ps1 -Status prints for the TIP registration:
# the machine DLL, the per-user DLL (or none) and the DLL a desktop process
# resolves. When a stale override exists the warning says who has to clean it up and
# where the steps are. Read-only.
function Get-FusionRegistrationStatus {
  param([hashtable]$Roots)
  if (-not $Roots) { $Roots = Get-FusionRegistrationRoots }
  $effective = Get-FusionEffectiveDll -Roots $Roots
  $stale = Test-FusionStaleUserComOverride -Effective $effective
  $hklm = if ($effective.HklmDll) { $effective.HklmDll } else { '(none)' }
  $hkcu = if (-not $effective.HkcuKey) {
    'none'
  } elseif ($effective.HkcuDll) {
    $effective.HkcuDll
  } else {
    '(key present, no DLL value)'
  }
  $resolved = if ($effective.EffectiveDll) { $effective.EffectiveDll } else { '(none)' }
  $lines = @(
    ("TIP registration: HKLM DLL: {0}" -f $hklm),
    ("                  HKCU DLL: {0}" -f $hkcu),
    ("                  effective DLL: {0} (from {1})" -f $resolved, $effective.Source)
  )
  $warnings = @()
  if ($stale) {
    $identity = Get-FusionTsfIdentity
    $classesKey = Join-Path (Join-Path $Roots.HkcuClasses 'CLSID') $identity.Clsid
    $warnings = @(
      ("WARNING: a per-user COM class at {0} points at {1}, not the machine DLL {2}." -f
        $classesKey, $(if ($effective.HkcuDll) { $effective.HkcuDll } else { '(no DLL value)' }), $hklm),
      '  Normal desktop applications load the per-user DLL; the taskbar search box (an AppContainer) uses the machine one.',
      '  Nothing in the package removes it: a per-user class belongs to the account that has it, so another',
      '  administrator cannot clean it up for this user. The signed-in user has to back the key up and delete',
      '  it, then sign out and back in. The steps are in the install section of the daily-use guide:',
      '  fusion-controller docs/windows-daily-use.md#1-install-upgrade-uninstall'
    )
  }
  return [pscustomobject]@{
    HklmDll      = $effective.HklmDll
    HkcuDll      = $effective.HkcuDll
    EffectiveDll = $effective.EffectiveDll
    Source       = $effective.Source
    Stale        = $stale
    Lines        = $lines
    Warnings     = $warnings
  }
}

# The per-user input state that outlives the machine-wide registration: the HKCU
# CTF\TIP key (written by EnableLanguageProfile, not by registration - it holds only
# `Enable = 1` under LanguageProfile\<lang>\<profile>) and this user's language-list
# tips. After an uninstall that removed only HKLM, the enable flag is what keeps a
# "ghost" input method visible in the user's input indicator.
function Get-FusionUserInputState {
  param([string]$TipRoot = 'HKCU:\SOFTWARE\Microsoft\CTF\TIP')
  $identity = Get-FusionTsfIdentity
  $clsid = $identity.Clsid
  $profile = $identity.Profile
  $tipKey = Join-Path $TipRoot $clsid
  $enableKey = "$tipKey\LanguageProfile\0x00000804\$profile"
  $enable = $null
  if (Test-Path -LiteralPath $enableKey) { $enable = (Get-Item -LiteralPath $enableKey).GetValue('Enable') }
  $tips = @()
  try {
    foreach ($language in @(Get-WinUserLanguageList)) {
      foreach ($entry in @($language.InputMethodTips)) { $tips += [string]$entry }
    }
  } catch {
    # A read-only inventory must not fail an uninstall when the query is unavailable.
  }
  $needle = "0804:$clsid$profile"
  $listed = @($tips | Where-Object { $_.ToUpperInvariant() -eq $needle.ToUpperInvariant() })
  return [pscustomobject]@{
    TipKey          = Test-Path -LiteralPath $tipKey
    EnableKey       = Test-Path -LiteralPath $enableKey
    Enable          = $enable
    FusionTip       = $needle
    FusionTipListed = ($listed.Count -gt 0)
    Tips            = $tips
  }
}

# Removes the per-user input state for one CLSID/profile: the HKCU CTF\TIP key and, if
# this user has one, the language-list tip. Current user only; nothing else is touched.
# `-Clsid`/`-Profile` exist so the proof can exercise this exact code against a
# synthetic key instead of the real registration.
function Remove-FusionUserInputState {
  param(
    [string]$TipRoot = 'HKCU:\SOFTWARE\Microsoft\CTF\TIP',
    [string]$Clsid = '',
    [string]$Profile = ''
  )
  if (-not $Clsid -or -not $Profile) {
    $identity = Get-FusionTsfIdentity
    if (-not $Clsid) { $Clsid = $identity.Clsid }
    if (-not $Profile) { $Profile = $identity.Profile }
  }
  $result = [pscustomobject]@{
    TipKey         = Join-Path $TipRoot $Clsid
    TipKeyExisted  = $false
    EnableWas      = $null
    TipKeyRemoved  = $false
    LanguageTip    = "0804:$Clsid$Profile"
    LanguageTipRemoved = $false
    Warning        = ''
  }
  if (Test-Path -LiteralPath $result.TipKey) {
    $result.TipKeyExisted = $true
    $enableKey = "$($result.TipKey)\LanguageProfile\0x00000804\$Profile"
    if (Test-Path -LiteralPath $enableKey) {
      $result.EnableWas = (Get-Item -LiteralPath $enableKey).GetValue('Enable')
    }
    Remove-Item -LiteralPath $result.TipKey -Recurse -Force
    $result.TipKeyRemoved = -not (Test-Path -LiteralPath $result.TipKey)
  }
  # The language list is the other place a user could still see the input method. It is
  # only rewritten when this user actually has the tip: rewriting it otherwise would
  # touch settings for nothing, and a failure here must not fail an uninstall.
  try {
    $needle = $result.LanguageTip
    $list = @(Get-WinUserLanguageList)
    $found = $false
    foreach ($language in $list) {
      # InputMethodTips is a get-only StringCollection: remove from it, do not assign.
      $tips = $language.InputMethodTips
      $doomed = @($tips | Where-Object { $_.ToUpperInvariant() -eq $needle.ToUpperInvariant() })
      foreach ($tip in $doomed) { [void]$tips.Remove($tip) }
      if ($doomed.Count -gt 0) { $found = $true }
    }
    if ($found) {
      Set-WinUserLanguageList -LanguageList $list -Force
      $result.LanguageTipRemoved = $true
    }
  } catch {
    $result.Warning = "the language list was not changed: $($_.Exception.Message)"
  }
  return $result
}

# Read-only process/module inventory shared by the installer's version-directory checks.
#
# Inputs: none. Every process visible to this token is considered; on Windows 11 the
# input method is global, so shell processes can hold a Fusion module long after the
# application that first activated it is gone.
# Output: [pscustomobject]@{ Modules = @([pscustomobject]@{ ProcessName; Pid;
#   SessionId; FileName }); UnreadableCount = <int> }. Modules contains one record per
#   readable loaded module; UnreadableCount is the number of processes whose modules
#   could not be enumerated.
# Failure: an unreadable (protected or other user's) process is counted and skipped;
#   it never fails the caller. This function never stops, signals, injects into or
#   otherwise touches a process, and writes nothing.
function Get-FusionLoadedModuleInventory {
  $modules = [Collections.Generic.List[object]]::new()
  $unreadable = 0
  foreach ($process in @(Get-Process -ErrorAction SilentlyContinue)) {
    try {
      $processModules = $process.Modules
      if (!$processModules) { continue }
      $name = $process.ProcessName
      $processId = $process.Id
      $sessionId = $process.SessionId
      foreach ($module in $processModules) {
        $fileName = $module.FileName
        if ($fileName) {
          $modules.Add([pscustomobject]@{
            ProcessName = $name
            Pid         = $processId
            SessionId   = $sessionId
            FileName    = $fileName
          })
        }
      }
    } catch {
      # Access denied (another user, protected process): counted once, never signalled.
      ++$unreadable
    }
  }
  return [pscustomobject]@{ Modules = $modules.ToArray(); UnreadableCount = $unreadable }
}

# Is any file under `Path` loaded as a module by a running process? Used before
# removing a version directory: a directory whose DLL an application still holds is
# kept and reported, never force-deleted (and never partially deleted, which a
# Remove-Item that fails halfway would do).
#
# Inputs: the version directory to test and an optional read-only inventory.
# Output: [pscustomobject]@{ InUse; Pids;
#   Names } with the same fields and meaning as before the R70 extraction. Failure:
#   unreadable processes are skipped by Get-FusionLoadedModuleInventory and do not
#   fail the check; nothing is touched or written.
function Test-DirectoryInUse {
  param([string]$Path, $Inventory = (Get-FusionLoadedModuleInventory))
  $prefix = $Path.TrimEnd('\') + '\'
  $pids = @()
  $names = @()
  $matchedPids = [Collections.Generic.HashSet[int]]::new()
  foreach ($module in $Inventory.Modules) {
    if ($module.FileName.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase) -and
        $matchedPids.Add($module.Pid)) {
      $pids += $module.Pid
      $names += "$($module.ProcessName)($($module.Pid))"
    }
  }
  $unique = @($pids | Sort-Object -Unique)
  return [pscustomobject]@{
    InUse = ($unique.Count -gt 0)
    Pids  = $unique
    Names = @($names | Sort-Object -Unique)
  }
}

# Private path helper for the R70 notice: a version directory is the parent of the
# `bin` folder that holds FusionTsf.dll, or the DLL's own parent when the layout is
# not the installed one (the detector test uses a scratch layout under its run root).
function Get-FusionTsfVersionDirectory([string]$ModulePath) {
  $binDir = Split-Path -Parent $ModulePath
  if ((Split-Path -Leaf $binDir) -ieq 'bin') { return (Split-Path -Parent $binDir) }
  return $binDir
}

# Read-only list of applications still holding a FusionTsf.dll from a version
# directory other than the one just installed.
#
# Inputs: the newly installed version directory (CurrentVersionDir), and an optional
#   ScopeRoot used only by the detector test to restrict the read to its scratch
#   tree. Production omits ScopeRoot and reads every visible process. Output:
#   [pscustomobject]@{ Holders = @([pscustomobject]@{ ProcessName; Pid; SessionId;
#   VersionDir }); UnreadableCount = <int> }, sorted by process name, PID and path.
# Failure: a process whose modules cannot be read is counted once in
#   UnreadableCount and skipped; it never fails the installer. This function only
#   reads process/module state: no process is stopped, signalled, injected into or
#   otherwise touched, and nothing is written.
function Get-FusionStaleTsfHolders {
  param(
    [Parameter(Mandatory = $true)][string]$CurrentVersionDir,
    [string]$ScopeRoot = ''
  )
  $current = $CurrentVersionDir.TrimEnd('\')
  $scopePrefix = ''
  if ($ScopeRoot) { $scopePrefix = $ScopeRoot.TrimEnd('\') + '\' }
  $seen = @{}
  $holders = @()
  $inventory = Get-FusionLoadedModuleInventory
  foreach ($module in $inventory.Modules) {
    if ([IO.Path]::GetFileName($module.FileName) -ine 'FusionTsf.dll') { continue }
    $versionDir = Get-FusionTsfVersionDirectory $module.FileName
    if ($scopePrefix -and !$versionDir.StartsWith($scopePrefix, [StringComparison]::OrdinalIgnoreCase)) { continue }
    if ($versionDir.Equals($current, [StringComparison]::OrdinalIgnoreCase)) { continue }
    $key = "{0}|{1}|{2}|{3}" -f $module.Pid, $module.SessionId, $module.ProcessName, $versionDir
    if ($seen.ContainsKey($key)) { continue }
    $seen[$key] = $true
    $holders += [pscustomobject]@{
      ProcessName = $module.ProcessName
      Pid         = $module.Pid
      SessionId   = $module.SessionId
      VersionDir  = $versionDir
    }
  }
  $holders = @($holders | Sort-Object ProcessName, Pid, VersionDir)
  return [pscustomobject]@{ Holders = $holders; UnreadableCount = $inventory.UnreadableCount }
}

# Private text helper: the notice is stored as UTF-8 Base64 so this PowerShell 5.1
# source stays ASCII and cannot be misread under the machine's code page.
function Convert-FusionR70NoticeText([string]$Base64) {
  return [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($Base64))
}

# Formats the R70 notice for Get-FusionStaleTsfHolders output.
#
# Inputs: the object returned by Get-FusionStaleTsfHolders. Output: one multi-line
# Chinese notice as a string, or an empty string when there are no holders, so the
# caller prints nothing extra in that case. Failure: none; this function only
# formats its input and never reads or writes process, registry or file state.
function Format-FusionStaleTsfNotice {
  param([Parameter(Mandatory = $true)]$Stale)
  if (!@($Stale.Holders).Count) { return '' }
  $lines = @((Convert-FusionR70NoticeText '5rOo5oSP77ya5Lul5LiL5bqU55So5LuN5Zyo5L2/55So5pen54mI6L6T5YWl5rOV77yM6YeN5ZCv5YmN5Y+v6IO95Y+q6IO96L6T5YWl6Iux5paH77yb5rOo6ZSA5ZCO6YeN5paw55m75b2V77yI5oiW6YeN5ZCv77yJ5Y2z5Y+v5LiA6LW35oGi5aSN44CC'))
  foreach ($holder in @($Stale.Holders)) {
    $lines += ("  {0} (PID {1}, session {2}) -> {3}" -f
      $holder.ProcessName, $holder.Pid, $holder.SessionId, $holder.VersionDir)
  }
  if ($Stale.UnreadableCount -gt 0) {
    $unreadable = Convert-FusionR70NoticeText 'ICDlj6bmnIkgezB9IOS4qui/m+eoi+aXoOazleivu+WPluaooeWdl++8jOacquS9nOWkhOeQhuOAgg=='
    $lines += ($unreadable -f $Stale.UnreadableCount)
  }
  $lines += (Convert-FusionR70NoticeText 'ICDor6bop4EgZnVzaW9uLWNvbnRyb2xsZXIgZG9jcy93aW5kb3dzLWRhaWx5LXVzZS5tZCMxLWluc3RhbGwtdXBncmFkZS11bmluc3RhbGzjgII=')
  return ($lines -join "`n")
}

# Copies a package into a version directory, touching only what differs.
#
# A reinstall into an existing version directory must not touch an identical DLL that
# processes still have mapped: on Windows 11 the input method is global, so
# FusionTsf.dll stays loaded in shell processes (explorer.exe, WindowsTerminal.exe, ...)
# until sign-out, and overwriting it would fail. A file whose SHA-256 already matches the
# manifest is skipped; a file that really must change but is in use returns a failure
# naming the file and every process holding it.
function Copy-FusionPackageFiles {
  param(
    [Parameter(Mandatory = $true)][string]$PackageDir,
    [Parameter(Mandatory = $true)][string]$VersionDir,
    [Parameter(Mandatory = $true)]$Entries
  )
  $result = [pscustomobject]@{ Copied = 0; Skipped = 0; Files = 0; Failure = $null }
  $expected = @{}
  foreach ($entry in @($Entries)) { $expected[($entry.path -replace '/', '\')] = $entry.sha256 }
  foreach ($relative in @($expected.Keys | Sort-Object)) {
    $source = Join-Path $PackageDir $relative
    $target = Join-Path $VersionDir $relative
    if (Test-Path -LiteralPath $target) {
      $existing = (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash
      if ($existing -eq $expected[$relative]) { $result.Skipped++; continue }
    }
    $parent = Split-Path -Parent $target
    if ($parent -and -not (Test-Path -LiteralPath $parent)) {
      New-Item -ItemType Directory -Force $parent | Out-Null
    }
    try {
      Copy-Item -LiteralPath $source -Destination $target -Force -ErrorAction Stop
      $result.Copied++
    } catch {
      $holders = Get-FusionFileHolders -Path $target
      $who = if ($holders.Names.Count -gt 0) {
        $holders.Names -join ', '
      } else {
        'no process has it mapped; the file is locked by a handle this script cannot identify'
      }
      $result.Failure = ("cannot replace {0}: {1} (holding processes: {2})" -f
        $relative, $_.Exception.Message.Trim(), $who)
      return $result
    }
  }
  # package.json is the manifest itself and is therefore not in its own file list.
  $manifest = Join-Path $PackageDir 'package.json'
  if (Test-Path -LiteralPath $manifest) {
    Copy-Item -LiteralPath $manifest -Destination $VersionDir -Force
  }
  $result.Files = @(Get-ChildItem -LiteralPath $VersionDir -Recurse -File).Count
  return $result
}

# The processes that have this exact file mapped as a module. Used by the installer when
# a file that must change cannot be replaced: the error names the holders instead of
# leaving a bare "access denied".
function Get-FusionFileHolders {
  param([string]$Path)
  $pids = @()
  $names = @()
  foreach ($process in @(Get-Process -ErrorAction SilentlyContinue)) {
    try {
      foreach ($module in $process.Modules) {
        if ($module.FileName.Equals($Path, [StringComparison]::OrdinalIgnoreCase)) {
          $pids += $process.Id
          $names += "$($process.ProcessName)($($process.Id))"
          break
        }
      }
    } catch { }
  }
  return [pscustomobject]@{
    Pids  = @($pids | Sort-Object -Unique)
    Names = @($names | Sort-Object -Unique)
  }
}

# Calls another PowerShell script and reports success without ever reading
# $LASTEXITCODE.
#
# `& script.ps1` does NOT set $LASTEXITCODE unless the callee calls `exit`, and when
# it does set it the value can also be a leftover from an earlier native command
# (the variable lives in the global scope, so it cannot even be cleared locally).
# Reading it under Set-StrictMode -Version 2.0 throws when it is unset - that is how
# a *successful* register.ps1 aborted the first elevated install (run 12:44). The
# contract is therefore $? plus try/catch: both a `throw` and a non-zero `exit`
# leave $? False.
function Invoke-PackageScript {
  param([string]$ScriptPath, [hashtable]$Parameters = @{})
  $outcome = [pscustomobject]@{ Ok = $true; Threw = $false; Error = '' }
  try {
    & $ScriptPath @Parameters
    $outcome.Ok = $?
  } catch {
    $outcome.Ok = $false
    $outcome.Threw = $true
    $outcome.Error = $_.Exception.Message
  }
  return $outcome
}

# Asks the running Host for an orderly stop through the product's own stop event
# and waits, bounded, for the process to exit. Never terminates anything: if the
# event cannot be opened (another principal, or no Host), it reports that instead.
function Stop-FusionHostOrderly {
  # -Pids restricts the stop to an already verified set (the WP7 restart tool passes
  # this user's/this session's pids), so a waiter never waits for another session's
  # Host. The stop event is per user x session either way.
  param([int]$TimeoutMs = 20000, [string]$InstallRoot = '', [int[]]$Pids = @())
  $eventName = Get-FusionStopEventName
  $hosts = @(Get-FusionHostState)
  if ($InstallRoot) {
    $hosts = @($hosts | Where-Object { $_.Path -and $_.Path.StartsWith($InstallRoot, [StringComparison]::OrdinalIgnoreCase) })
  }
  if ($Pids.Count -gt 0) {
    $hosts = @($hosts | Where-Object { $Pids -contains $_.Id })
  }
  $result = [pscustomobject]@{
    EventName = $eventName
    Found     = ($hosts.Count -gt 0)
    Pids      = @($hosts | ForEach-Object { $_.Id })
    Signalled = $false
    Exited    = $true
    WaitedMs  = 0
    Error     = $null
  }
  if ($hosts.Count -eq 0) { return $result }

  $handle = [FusionNative]::OpenEventW(0x0002, $false, $eventName) # EVENT_MODIFY_STATE
  if ($handle -eq [IntPtr]::Zero) {
    $result.Signalled = $false
    $result.Exited = $false
    $result.Error = "cannot open the stop event for this principal (Win32 $([Runtime.InteropServices.Marshal]::GetLastWin32Error()))"
    return $result
  }
  try {
    $result.Signalled = [FusionNative]::SetEvent($handle)
  } finally {
    [void][FusionNative]::CloseHandle($handle)
  }
  $watch = [Diagnostics.Stopwatch]::StartNew()
  while ($watch.ElapsedMilliseconds -lt $TimeoutMs) {
    $alive = @($result.Pids | Where-Object { Get-Process -Id $_ -ErrorAction SilentlyContinue })
    if ($alive.Count -eq 0) { break }
    Start-Sleep -Milliseconds 100
  }
  $result.WaitedMs = [int]$watch.ElapsedMilliseconds
  $result.Exited = (@($result.Pids | Where-Object { Get-Process -Id $_ -ErrorAction SilentlyContinue }).Count -eq 0)
  return $result
}

# --- U7: the tray surface ---------------------------------------------------
#
# The tray is a separate per-user process with its own logon task. Nothing here
# starts or stops the Host; these helpers only (a) ask a running tray to exit
# through its own window so the icon is removed and the version directory is
# released, and (b) write the short-lived "a restart is in progress" marker that
# keeps an intentional stop from being reported as a Host failure.

# The tray's product identity is its location, not its name: an installed tray is
# always <install root>\<version>\bin\FusionTray.exe. Any version directory is
# legitimate - an upgrade must be able to stop the previous version's tray - while
# a same-named executable anywhere else is not the product and is never touched.
function Test-FusionTrayPath {
  param([string]$Path, [string]$InstallRoot)
  if (-not $Path) { return $false }
  $suffix = '\bin\FusionTray.exe'
  if (-not $Path.EndsWith($suffix, [StringComparison]::OrdinalIgnoreCase)) { return $false }
  $versionDir = $Path.Substring(0, $Path.Length - $suffix.Length)
  $leaf = [System.IO.Path]::GetFileName($versionDir)
  if (-not $leaf -or $leaf -eq '.' -or $leaf -eq '..') { return $false }
  $parent = [System.IO.Path]::GetDirectoryName($versionDir)
  if (-not $parent) { return $false }
  $expected = [System.IO.Path]::GetFullPath($InstallRoot).TrimEnd('\')
  return [string]::Equals($parent.TrimEnd('\'), $expected, [StringComparison]::OrdinalIgnoreCase)
}

# Running tray processes, each with the identity the caller needs to decide whether
# it may act: path, owner, session and whether all three match this user, this
# session and the product path. An owner that cannot be read is "unverified",
# never "mine". One inventory feeds the wait loop, the installer's single-instance
# count and the fallback, so none of them can disagree about which processes count.
function Get-FusionTrayState {
  param([string]$InstallRoot = (Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'Fcitx5 Fusion'))
  $sessionId = (Get-Process -Id $PID).SessionId
  $me = [System.Security.Principal.WindowsIdentity]::GetCurrent().Name
  $result = @()
  foreach ($process in @(Get-Process -Name FusionTray -ErrorAction SilentlyContinue)) {
    $path = $null
    try { $path = $process.Path } catch { }
    $owner = ''
    try {
      $cim = Get-CimInstance Win32_Process -Filter "ProcessId=$($process.Id)" -ErrorAction Stop
      if ($cim) {
        $who = Invoke-CimMethod -InputObject $cim -MethodName GetOwner -ErrorAction Stop
        if ($who -and $who.User) { $owner = "$($who.Domain)\$($who.User)" }
      }
    } catch { }
    $started = $null
    try { $started = $process.StartTime } catch { }
    $productPath = Test-FusionTrayPath -Path $path -InstallRoot $InstallRoot
    $result += [pscustomobject]@{
      Id          = $process.Id
      Path        = $path
      User        = $owner
      SessionId   = $process.SessionId
      StartTime   = $started
      ProductPath = $productPath
      Verified    = ($process.SessionId -eq $sessionId -and $owner -eq $me -and $productPath)
    }
  }
  return $result
}

# Asks the tray to exit the way its own Exit command does: WM_CLOSE to the window
# class it registers, sent only to a window whose owning process is in the verified
# set. Falls back to a bounded Stop-Process - re-reading identity first, never
# reusing the earlier list - and says so: an upgrade must not leave an old tray
# holding a version directory, and must not silently kill a responsive one either.
function Stop-FusionTray {
  param(
    [int]$TimeoutMs = 5000,
    [string]$InstallRoot = (Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'Fcitx5 Fusion')
  )
  $result = [pscustomobject]@{
    Found     = $false
    Requested = $false
    Exited    = $true
    Forced    = $false
    Pids      = @()
    Untouched = @()
    WaitedMs  = 0
  }
  $trays = @(Get-FusionTrayState -InstallRoot $InstallRoot)
  # Anything that is not verifiably this user's tray in this session, running from
  # the product's install root, is reported and left alone.
  $result.Untouched = @($trays | Where-Object { -not $_.Verified } | ForEach-Object { $_.Id })
  $mine = @($trays | Where-Object { $_.Verified })
  if ($mine.Count -eq 0) { return $result }
  $result.Found = $true
  $result.Pids = @($mine | ForEach-Object { $_.Id })

  $window = [FusionNative]::FindTrayWindow([int[]]$result.Pids)
  if ($window -ne [IntPtr]::Zero) {
    # WM_CLOSE (0x0010): the tray removes its icon and exits on its own path.
    $result.Requested = [FusionNative]::PostMessageW($window, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero)
  }

  $watch = [Diagnostics.Stopwatch]::StartNew()
  while ($watch.ElapsedMilliseconds -lt $TimeoutMs) {
    if (@(Get-FusionTrayState -InstallRoot $InstallRoot | Where-Object { $_.Verified }).Count -eq 0) { break }
    Start-Sleep -Milliseconds 100
  }
  $result.WaitedMs = [int]$watch.ElapsedMilliseconds
  $left = @(Get-FusionTrayState -InstallRoot $InstallRoot | Where-Object { $_.Verified })
  if ($left.Count -gt 0) {
    # Identity is read again immediately before terminating: a pid that was ours a
    # moment ago is not proof that the process still is.
    foreach ($tray in $left) {
      $still = @(Get-FusionTrayState -InstallRoot $InstallRoot |
          Where-Object { $_.Verified -and $_.Id -eq $tray.Id })
      if ($still.Count -eq 1) { Stop-Process -Id $tray.Id -Force -ErrorAction SilentlyContinue }
    }
    $result.Forced = $true
    $deadline = (Get-Date).AddSeconds(5)
    while ((Get-Date) -lt $deadline -and
      @(Get-FusionTrayState -InstallRoot $InstallRoot | Where-Object { $_.Verified }).Count -gt 0) {
      Start-Sleep -Milliseconds 100
    }
  }
  $result.Exited = (@(Get-FusionTrayState -InstallRoot $InstallRoot | Where-Object { $_.Verified }).Count -eq 0)
  return $result
}

# %LOCALAPPDATA%\fusion-tray\restart-in-progress - read by the tray, written by
# restart-host.ps1 (and by install/uninstall around their Host stop). A marker
# older than the tray's freshness bound is ignored by the tray, so a crash that
# left one behind cannot silence a later real exit.
function Get-FusionTrayMarkerPath {
  return (Join-Path (Join-Path $env:LOCALAPPDATA 'fusion-tray') 'restart-in-progress')
}

function Start-FusionRestartMarker {
  $path = Get-FusionTrayMarkerPath
  try {
    $parent = Split-Path -Parent $path
    if (-not (Test-Path -LiteralPath $parent)) { New-Item -ItemType Directory -Force $parent | Out-Null }
    Set-Content -LiteralPath $path -Value ([DateTime]::UtcNow.ToString('o')) -Encoding Ascii
  } catch {
    # Best effort: an unwritable marker only costs a possible "Host stopped"
    # balloon while this operation runs, so it must not fail an install.
  }
  return $path
}

function Clear-FusionRestartMarker {
  $path = Get-FusionTrayMarkerPath
  try {
    if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Force -ErrorAction SilentlyContinue }
  } catch {
    # Best effort: the tray ignores a marker older than its freshness bound, so a
    # leftover cannot silence a later real exit - and this runs in a finally block.
  }
}
