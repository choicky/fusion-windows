# Stage 6 WP4 shared helpers for install.ps1 / uninstall.ps1 / verify-wp4.ps1.
#
# Lifecycle helpers also maintain the tray suppression marker. Stop-FusionHostOrderly
# asks a running Host for an *orderly* stop through the product's own named stop
# event, and Stop-FusionTray asks the tray to exit through its window, force-stopping
# only a verified tray that does not answer. Both act only on processes whose user,
# session and product path this file has verified. The per-user COM class is only
# ever read here: a stale one is reported, never removed (the R57 cleanup was retired
# 2026-12-06 because HKCU belongs to the account that has it). Nothing here writes
# user data.

Set-StrictMode -Version 2.0
$script:FusionOrderlyStopMs = 20000

if (-not ('FusionNative' -as [type])) {
  Add-Type -Namespace '' -Name 'FusionNative' -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError = true)]
private static extern bool K32EnumProcessModulesEx(System.IntPtr process,
    [System.Runtime.InteropServices.Out] System.IntPtr[] modules, int size, out int needed, uint filter);
[System.Runtime.InteropServices.DllImport("kernel32.dll", CharSet = System.Runtime.InteropServices.CharSet.Unicode, ExactSpelling = true)]
private static extern int K32GetModuleFileNameExW(System.IntPtr process, System.IntPtr module,
    System.Text.StringBuilder path, int size);

public static string[] ModulePaths(int pid) {
  System.IntPtr process = OpenProcess(0x0410, false, pid); // QUERY_INFORMATION | VM_READ
  if (process == System.IntPtr.Zero) return null;
  try {
    var modules = new System.IntPtr[256];
    int needed;
    for (;;) {
      int bytes = modules.Length * System.IntPtr.Size;
      if (!K32EnumProcessModulesEx(process, modules, bytes, out needed, 3)) return null; // LIST_MODULES_ALL
      if (needed <= bytes) break;
      modules = new System.IntPtr[needed / System.IntPtr.Size + 64];
    }
    var paths = new System.Collections.Generic.List<string>();
    var path = new System.Text.StringBuilder(512);
    for (int i = 0; i < needed / System.IntPtr.Size; i++) {
      int n = K32GetModuleFileNameExW(process, modules[i], path, path.Capacity);
      if (n == path.Capacity) {
        path.EnsureCapacity(32768);
        n = K32GetModuleFileNameExW(process, modules[i], path, path.Capacity);
      }
      if (n > 0 && n < path.Capacity) paths.Add(path.ToString());
    }
    return paths.ToArray();
  } finally { CloseHandle(process); }
}

[System.Runtime.InteropServices.DllImport("dbghelp.dll", SetLastError = true)]
public static extern bool MiniDumpWriteDump(System.IntPtr process, uint pid,
    Microsoft.Win32.SafeHandles.SafeFileHandle file, uint type, System.IntPtr exception,
    System.IntPtr stream, System.IntPtr callback);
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
[System.Runtime.InteropServices.DllImport("wtsapi32.dll", EntryPoint="WTSQuerySessionInformationW")]
private static extern bool QuerySession(System.IntPtr server, int session, int field, out System.IntPtr data, out int bytes);
[System.Runtime.InteropServices.DllImport("wtsapi32.dll")]
private static extern void WTSFreeMemory(System.IntPtr data);
public static string SessionField(int field) {
  System.IntPtr data;
  int bytes;
  if (!QuerySession(System.IntPtr.Zero, -1, field, out data, out bytes)) return null;
  try { return System.Runtime.InteropServices.Marshal.PtrToStringUni(data); }
  finally { WTSFreeMemory(data); }
}
'@
}

# Both setup and uninstall use these exact menu paths.
function Get-FusionShortcuts([string]$Folder) {
  @{
    Settings = Join-Path $Folder 'Fusion 设置.lnk'
    Restart = Join-Path $Folder '重启输入法后台.lnk'
    Legacy = @((Join-Path $Folder 'Fusion Settings.lnk'), (Join-Path $Folder 'Restart FusionHost.lnk'))
  }
}

# WScript.Shell saves through the ANSI code page. Stage in the protected version
# directory outside the menu, then publish the Unicode name with .NET.
function Save-FusionShortcut($Shell, $Path, $VersionDir, $Target, $Arguments, $Description) {
  $stage = [IO.Directory]::CreateDirectory((Join-Path $VersionDir ([guid]::NewGuid().ToString('N'))))
  $temp = Join-Path $stage.FullName 'shortcut.lnk'
  try {
    $link = $Shell.CreateShortcut($temp)
    $link.TargetPath = $Target
    $link.Arguments = $Arguments
    $link.WorkingDirectory = $VersionDir
    $link.IconLocation = "$Target,0"
    $link.Description = $Description
    $link.Save()
    if (![IO.File]::Exists($Path)) {
      [IO.File]::Move($temp, $Path)
    } elseif ([IO.Path]::GetPathRoot($Path) -eq [IO.Path]::GetPathRoot($temp)) {
      [IO.File]::Replace($temp, $Path, [System.Management.Automation.Language.NullString]::Value)
    } else {
      # A redirected menu can be on another volume.
      [IO.File]::Copy($temp, $Path, $true)
    }
  } finally {
    [IO.File]::Delete($temp)
    $stage.Delete()
  }
}

# Delete only the named Fusion links, retaining current names on upgrade.
function Remove-FusionShortcuts([string]$Folder, [switch]$LegacyOnly) {
  $links = Get-FusionShortcuts $Folder
  $paths = $links.Legacy
  if (!$LegacyOnly) { $paths += $links.Settings, $links.Restart }
  foreach ($path in $paths) {
    if ([IO.File]::Exists($path)) {
      [IO.File]::Delete($path)
      Write-Host "  removed $path"
    }
  }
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
  param([string]$Base = '', [ValidateSet('x64','x86')][string]$Arch = 'x64')
  # Test stores are distinct even when WOW64 shares the parent key.
  $classes = if ($Arch -eq 'x86') { 'Classes32' } else { 'Classes' }
  if ($Base) {
    return @{
      Arch = $Arch
      HklmClasses = Join-Path $Base "machine\$classes"
      HkcuClasses = Join-Path $Base "user\$classes"
      HklmTip     = Join-Path $Base 'machine\CTF\TIP'
      HkcuTip     = Join-Path $Base 'user\CTF\TIP'
    }
  }
  return @{
    Arch = $Arch
    HklmClasses = 'HKLM:\SOFTWARE\Classes'
    HkcuClasses = 'HKCU:\SOFTWARE\Classes'
    HklmTip     = 'HKLM:\SOFTWARE\Microsoft\CTF\TIP'
    HkcuTip     = 'HKCU:\SOFTWARE\Microsoft\CTF\TIP'
  }
}

# The classes path selects the hive (including for both simulated hives).
# Never rely on the bitness of the PowerShell registry provider.
function Get-FusionClassLocation([string]$Classes, [string]$Arch) {
  if ($Classes -notmatch '^(HKCU|HKLM):\\(.+)$') { throw 'Invalid classes root' }
  $hive = if ($Matches[1] -eq 'HKCU') { 'CurrentUser' } else { 'LocalMachine' }
  $path = $Matches[2] + '\CLSID\' + (Get-FusionTsfIdentity).Clsid
  $view = if ($Arch -eq 'x86') { 'Registry32' } else { 'Registry64' }
  return @{ Hive = $hive; View = $view; Path = $path }
}

function Get-FusionClass([string]$Classes, [string]$Arch) {
  $location = Get-FusionClassLocation $Classes $Arch
  $base = [Microsoft.Win32.RegistryKey]::OpenBaseKey($location.Hive, $location.View)
  try {
    $key = $base.OpenSubKey($location.Path)
    if (!$key) { return }
    try {
      $server = $key.OpenSubKey('InprocServer32')
      $dll = $null
      if ($server) {
        try { $dll = $server.GetValue('') } finally { $server.Dispose() }
      }
      return [pscustomobject]@{ Dll = $dll; HasServer = [bool]$server }
    } finally { $key.Dispose() }
  } finally { $base.Dispose() }
}

# Keep COM lookup independent of TIP read failures. Missing and inaccessible
# keys have different meanings to the cleanup guard.
function Get-FusionProfileStore([string]$TipRoot) {
  $id = Get-FusionTsfIdentity
  $path = Join-Path $TipRoot $id.Clsid
  $store = [pscustomobject]@{ Status = 'Absent'; TipKey = $false; Category = $false; Languages = @() }
  try {
    try { $key = Get-Item -LiteralPath $path -ErrorAction Stop }
    catch [System.Management.Automation.ItemNotFoundException] { return $store }
    $store.TipKey = $true
    $store.Status = 'Present'
    $store.Category = $key.GetSubKeyNames() -contains 'Category'
    if ($key.GetSubKeyNames() -contains 'LanguageProfile') {
      foreach ($language in Get-ChildItem -LiteralPath "$path\LanguageProfile" -ErrorAction Stop) {
        $name = $language.PSChildName
        $present = $language.GetSubKeyNames() -contains $id.Profile
        $code = $null
        $enable = $null
        if ($name -match '\A0x0000([0-9a-f]{4})\z' -and $Matches[1] -ne '0000') {
          $code = $Matches[1].ToUpperInvariant()
        } elseif ($present) { $store.Status = 'Ambiguous' }
        if ($present) {
          $pair = Get-Item -LiteralPath (Join-Path $language.PSPath $id.Profile) -ErrorAction Stop
          if ($pair.GetValueNames() -contains 'Enable') {
            if ($pair.GetValueKind('Enable') -eq 'DWord') { $enable = $pair.GetValue('Enable') }
            else { $store.Status = 'Ambiguous' }
          }
        }
        $store.Languages += [pscustomobject]@{
          Language = $name; LangId = $code; Profile = $present; Enable = $enable
        }
      }
    }
  } catch { $store.Status = 'Unreadable' }
  return $store
}

function Get-FusionProfileStores($Roots) {
  if (!$Roots) { $Roots = Get-FusionRegistrationRoots }
  [pscustomobject]@{
    Machine = Get-FusionProfileStore $Roots.HklmTip
    User = Get-FusionProfileStore $Roots.HkcuTip
  }
}

# Registration inventory (same keys tools/tsf/check-state.ps1 inspects), as data.
function Get-FusionRegistrationState {
  param([hashtable]$Roots)
  if (-not $Roots) { $Roots = Get-FusionRegistrationRoots }
  $result = @()
  foreach ($entry in @(
      @{ Hive = 'HKLM'; Classes = $Roots.HklmClasses; Tip = $Roots.HklmTip },
      @{ Hive = 'HKCU'; Classes = $Roots.HkcuClasses; Tip = $Roots.HkcuTip })) {
    $class = Get-FusionClass $entry.Classes $Roots.Arch
    $store = Get-FusionProfileStore $entry.Tip
    $dll = if ($class) { $class.Dll }
    $result += [pscustomobject]@{
      Hive      = $entry.Hive
      ClassKey  = [bool]$class
      ComKey    = ($class -and $class.HasServer)
      Dll       = $dll
      DllExists = if ($dll) { Test-Path -LiteralPath $dll } else { $false }
      TipKey    = $store.TipKey
      Category  = $store.Category
      Languages = $store.Languages
      StoreStatus = $store.Status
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
    Priority  = $task.Settings.Priority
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
  return Resolve-FusionEffectiveDll @(Get-FusionRegistrationState -Roots $Roots)
}

function Resolve-FusionEffectiveDll($state) {
  $identity = Get-FusionTsfIdentity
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

# Collect both views once so each resolution describes the same snapshot.
function Get-FusionRegistrationSnapshot([string]$Base = '') {
  $snapshot = [ordered]@{ Registration = [ordered]@{}; EffectiveDll = [ordered]@{}; DllSource = [ordered]@{} }
  foreach ($arch in 'x64','x86') {
    $roots = Get-FusionRegistrationRoots -Base $Base -Arch $arch
    $entries = @(Get-FusionRegistrationState -Roots $roots)
    $effective = Resolve-FusionEffectiveDll $entries
    $snapshot.Registration[$arch] = $entries
    $snapshot.EffectiveDll[$arch] = $effective.EffectiveDll
    $snapshot.DllSource[$arch] = $effective.Source
  }
  return $snapshot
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
    ("TIP registration ({0}): HKLM DLL: {1}" -f $Roots.Arch, $hklm),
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
    Arch         = $Roots.Arch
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
# Match a whole token. The GUID parser alone also accepts noncanonical spellings.
function Get-FusionTokenLanguage([string]$Token, $Identity = (Get-FusionTsfIdentity)) {
  if ($Token -notmatch '\A([0-9a-f]{4}):(\{[0-9a-f-]{36}\})(\{[0-9a-f-]{36}\})\z') { return }
  $a = $b = [guid]::Empty
  if ([guid]::TryParseExact($Matches[2], 'B', [ref]$a) -and
      [guid]::TryParseExact($Matches[3], 'B', [ref]$b) -and
      $a -eq [guid]$Identity.Clsid -and $b -eq [guid]$Identity.Profile) {
    return $Matches[1].ToUpperInvariant()
  }
}

function Get-FusionLanguageList {
  # Windows PowerShell returns one List[WinUserLanguage]. Keep it intact for
  # Set-WinUserLanguageList, including when it has zero or one entries.
  $list = Get-WinUserLanguageList -ErrorAction Stop
  return ,$list
}

function Get-FusionLanguageState {
  $state = [pscustomobject]@{ Status = 'Unreadable'; Chinese = $false; Tips = @(); Fusion = @(); Languages = @() }
  try {
    $list = Get-FusionLanguageList
    foreach ($language in $list) {
      $state.Languages += [pscustomobject]@{
        LanguageTag = $language.LanguageTag
        Tips = @($language.InputMethodTips)
      }
      if ($language.LanguageTag -in 'zh-Hans-CN','zh-CN') { $state.Chinese = $true }
      foreach ($token in $language.InputMethodTips) {
        $state.Tips += [string]$token
        $code = Get-FusionTokenLanguage $token
        if ($code) { $state.Fusion += $code }
      }
    }
    $state.Status = if ($list.Count) { 'Present' } else { 'Absent' }
  } catch { $state.Chinese = $null }
  return $state
}

# The Windows Language settings handler stores this exact value. Only a
# successful enumeration can establish absence. A failed cmdlet adds no evidence.
function Get-FusionStoredOverride {
  $key = Get-Item -LiteralPath 'HKCU:\Control Panel\International\User Profile' -ErrorAction Stop
  if ($key.GetValueNames() -notcontains 'InputMethodOverride') { return }
  if ($key.GetValueKind('InputMethodOverride') -ne 'String') { throw 'Unknown override type' }
  $value = $key.GetValue('InputMethodOverride', $null, [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
  if (!$value) { throw 'Empty or changed override' }
  return $value
}

function Get-FusionOverrideState {
  try {
    $value = Get-FusionStoredOverride
    $token = $null
    $commandOK = $false
    try {
      $reported = Get-WinDefaultInputMethodOverride -ErrorAction Stop
      $commandOK = $true
    } catch { }
    if ($commandOK) {
      if ($null -ne $reported) { $token = $reported.InputMethodTip }
      if (($null -eq $token) -ne ($null -eq $value) -or ($token -and $token -ne $value)) { return 'Unknown' }
    }
    if ($null -eq $value) { return 'Absent' }
    $code = Get-FusionTokenLanguage $value
    if ($code -eq '0804') { return 'ChineseFusion' }
    if ($code) { return 'LegacyFusion' }
    $guid = '\{[0-9a-f]{8}-(?:[0-9a-f]{4}-){3}[0-9a-f]{12}\}'
    if ($value -match "\A[0-9a-f]{4}:(?:[0-9a-f]{8}|$guid$guid)\z") { return 'Other' }
  } catch { }
  return 'Unknown'
}

function Get-FusionUserInputState {
  param([string]$TipRoot = 'HKCU:\SOFTWARE\Microsoft\CTF\TIP')
  $identity = Get-FusionTsfIdentity
  $store = Get-FusionProfileStore $TipRoot
  $chinese = @($store.Languages | Where-Object { $_.Profile -and $_.LangId -eq '0804' })
  $list = Get-FusionLanguageState
  [pscustomobject]@{
    TipKey = $store.TipKey
    EnableKey = ($chinese.Count -eq 1)
    Enable = if ($chinese.Count) { $chinese[0].Enable } else { $null }
    FusionTip = "0804:$($identity.Clsid)$($identity.Profile)"
    FusionTipListed = ($list.Fusion -contains '0804')
    Tips = $list.Tips
    Store = $store
    LanguageList = $list
    Override = Get-FusionOverrideState
  }
}

function Test-FusionSessionUser {
  try {
    $user = [FusionNative]::SessionField(5) # WTSUserName
    $domain = [FusionNative]::SessionField(7) # WTSDomainName
    if (!$user -or !$domain) { return $null }
    $account = [Security.Principal.NTAccount]::new($domain, $user)
    return $account.Translate([Security.Principal.SecurityIdentifier]).Equals(
      [Security.Principal.WindowsIdentity]::GetCurrent().User)
  } catch { return $null }
}

function Get-FusionExtras($Stores) {
  @($Stores.Machine.Languages + $Stores.User.Languages) |
    Where-Object { $_.Profile -and $_.LangId -and $_.LangId -ne '0804' } |
    Select-Object -ExpandProperty LangId | Sort-Object -Unique
}

function Get-FusionCleanupBlockers($Stores, $Languages, $Override, $SameUser, $Effective, $Installed) {
  if ($true -ne $SameUser) { '无法确认安装账户与登录账户相同，请用登录账户重新运行安装程序。' }
  if (!$Installed -or !$Effective -or $Effective -ne $Installed) { '无法确认当前使用的输入法组件，请检查安装日志。' }
  if ($Stores.Machine.Status -ne 'Present' -or $Stores.User.Status -ne 'Present') {
    '注册信息缺失或无法确认，请检查安装日志。'
  }
  if (!@($Stores.Machine.Languages | Where-Object { $_.Profile -and $_.LangId -eq '0804' }).Count) {
    '未确认中文 Fusion 输入法已注册，请重新运行安装程序。'
  }
  if (!@($Stores.User.Languages | Where-Object { $_.Profile -and $_.LangId -eq '0804' -and $_.Enable -eq 1 }).Count) {
    '请确认中文 Fusion 输入法已启用，再重新运行安装程序。'
  }
  if ($Languages.Status -notin 'Present','Absent' -or $null -eq $Languages.Chinese) {
    '无法读取语言列表，请检查 Windows 语言设置后重试。'
  } elseif ($Languages.Status -eq 'Absent' -or $Languages.Chinese -ne $true) {
    "请在 Windows 设置的‘时间和语言’中添加中文（简体，中国），然后按 Win+Space 确认能选到 Fusion 输入法，再重新运行安装程序。"
  }
  if ($Override -eq 'LegacyFusion') {
    '请在 Windows 高级键盘设置中选择中文 Fusion 输入法作为默认输入法，再重新运行安装程序。'
  } elseif ($Override -notin 'Absent','ChineseFusion','Other','NotNeeded') {
    '无法确认默认输入法，请检查 Windows 高级键盘设置，再重新运行安装程序。'
  }
}

function Invoke-FusionProfileRemoval([string]$Dll, [string[]]$Codes) {
  $argument = '/s /n /i:remove-profiles:' + ($Codes -join ',') + ' "' + $Dll + '"'
  $p = Start-Process -FilePath "$env:SystemRoot\System32\regsvr32.exe" -ArgumentList $argument -Wait -PassThru -WindowStyle Hidden
  return $p.ExitCode
}

# No recursive delete on upgrade. Do not remove a shared language parent.
function Remove-FusionLegacyEnablement($Roots, [string]$Code) {
  if ($Code -notmatch '\A[0-9a-f]{4}\z' -or $Code -in '0804','0000') { throw 'Invalid target' }
  $id = Get-FusionTsfIdentity
  $parent = Join-Path $Roots.HkcuTip "$($id.Clsid)\LanguageProfile\0x0000$Code"
  $key = Get-Item -LiteralPath $parent -ErrorAction Stop
  if ($key.GetSubKeyNames() -notcontains $id.Profile) { return }
  # Leave the language container in place, including its values and sibling profiles.
  $writable = $key.OpenSubKey('', $true)
  try { $writable.DeleteSubKey($id.Profile, $false) }
  finally { if ($writable) { $writable.Dispose() } }
}

function Get-FusionListWarnings($List) {
  if ($List.Status -eq 'Unreadable') { '无法读取用户语言列表，请检查 Windows 语言设置。' }
  foreach ($code in $List.Fusion | Where-Object { $_ -ne '0804' } | Sort-Object -Unique) {
    "语言列表中的 Fusion 条目（$code）已保留，请在 Windows 语言设置中核对。"
  }
}

# Returns only messages for the owner. No message on an ordinary clean run.
function Invoke-FusionRegistrationCleanup([string]$Installed, [string]$Effective, $Roots) {
  if (!$Roots) { $Roots = Get-FusionRegistrationRoots }
  try {
    $stores = Get-FusionProfileStores $Roots
    $same = Test-FusionSessionUser
    if ($true -ne $same) {
      '无法确认安装账户与登录账户相同，跳过清理。请用登录账户重新运行安装程序。'
      return
    }
    $list = Get-FusionLanguageState
    $extras = @(Get-FusionExtras $stores)
    # The override protects profiles from removal. All general setup checks still apply.
    $override = if (!$extras.Count -and $stores.Machine.Status -eq 'Present' -and $stores.User.Status -eq 'Present') {
      'NotNeeded'
    } else { Get-FusionOverrideState }
    Write-Host ("Fusion profiles: machine={0} user={1} extra={2} list={3} override={4}" -f
      $stores.Machine.Status,$stores.User.Status,($extras -join ','),$list.Status,$override)
    Get-FusionListWarnings $list
    $blocked = @(Get-FusionCleanupBlockers $stores $list $override $same $Effective $Installed)
    if ($blocked.Count) {
      if ($extras.Count) { '已保留其他语言的 Fusion 注册。' }
      $blocked
      return
    }
    if (!$extras.Count) { return }
    try {
      $exitCode = Invoke-FusionProfileRemoval $Installed $extras
      if ($exitCode -ne 0) { "Fusion 注册清理失败（$exitCode），请检查日志并重试。" }
    } catch { '无法调用 Fusion 注册清理，请重新运行安装程序。' }
    $after = Get-FusionProfileStores $Roots
    if ($after.User.Status -eq 'Present') {
      foreach ($code in $extras) {
        if (@($after.User.Languages | Where-Object { $_.Profile -and $_.LangId -eq $code }).Count) {
          try { Remove-FusionLegacyEnablement $Roots $code }
          catch { "用户注册清理失败（$code），请检查日志。" }
        }
      }
    }
    $final = Get-FusionProfileStores $Roots
    $left = @(Get-FusionExtras $final)
    $issues = @(Get-FusionCleanupBlockers $final $list $override $same $Effective $Installed)
    if ($issues.Count -or $left.Count -or $after.Machine.Status -ne 'Present' -or $after.User.Status -ne 'Present') {
      "Fusion 注册清理未完成（HKLM=$($final.Machine.Status)，HKCU=$($final.User.Status)，剩余语言=$($left -join ',')），请重试。"
      $issues
    } else { Write-Host 'Fusion profile readback: only 0804 remains.' }
  } catch { '无法完成 Fusion 注册清理，请检查日志并重试。' }
}

function Get-FusionUninstallWarnings($Roots) {
  $stores = Get-FusionProfileStores $Roots
  foreach ($name in 'Machine','User') {
    $store = $stores.$name
    if ($store.Status -ne 'Absent') {
      $codes = @($store.Languages | Where-Object Profile | Select-Object -ExpandProperty Language)
      "Incomplete Fusion removal ($name): $($store.Status) $($codes -join ',')"
    }
  }
  if ((Test-FusionSessionUser) -ne $true) { 'Personal state unverified for signed-in account.'; return }
  $list = Get-FusionLanguageState
  Get-FusionListWarnings $list
  if ($list.Fusion -contains '0804') { 'Incomplete removal: 0804 Fusion language-list entry remains.' }
  $override = Get-FusionOverrideState
  if ($override -in 'LegacyFusion','ChineseFusion') { 'Default override still names Fusion. Check Advanced keyboard settings.' }
  if ($override -eq 'Unknown') { 'Default override unreadable or ambiguous.' }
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
    $target = @{ Clsid = $Clsid; Profile = $Profile }
    $list = Get-FusionLanguageList
    $found = $false
    foreach ($language in $list) {
      # InputMethodTips is a get-only StringCollection: remove from it, do not assign.
      $tips = $language.InputMethodTips
      $doomed = @($tips | Where-Object { (Get-FusionTokenLanguage $_ $target) -eq '0804' })
      foreach ($tip in $doomed) { [void]$tips.Remove($tip) }
      if ($doomed.Count -gt 0) { $found = $true }
    }
    if ($found) {
      Set-WinUserLanguageList -LanguageList $list -Force -ErrorAction Stop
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
      $processModules = [FusionNative]::ModulePaths($process.Id)
      if (!$processModules) { ++$unreadable; continue }
      $name = $process.ProcessName
      $processId = $process.Id
      $sessionId = $process.SessionId
      foreach ($fileName in $processModules) {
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
#   fail the inventory. Before deletion, independently try both possible TIP
#   files with exclusive write access. An unmapped/missing file is harmless.
function Test-FusionTipFilesFree([string]$Directory) {
  foreach ($bin in 'bin','bin32') {
    $file = [IO.Path]::Combine($Directory, $bin, 'FusionTsf.dll')
    try {
      $handle = [IO.File]::Open($file, 'Open', 'Write', 'None')
      $handle.Dispose()
    } catch [IO.FileNotFoundException], [IO.DirectoryNotFoundException] {
      continue
    } catch { return $false }
  }
  return $true
}

function Test-DirectoryInUse {
  param([string]$Path, $Inventory = (Get-FusionLoadedModuleInventory), [switch]$BeforeRemoval)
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
    InUse = ($unique.Count -gt 0 -or ($BeforeRemoval -and !(Test-FusionTipFilesFree $Path)))
    Pids  = $unique
    Names = @($names | Sort-Object -Unique)
  }
}

# Private path helper for the R70 notice: a version directory is the parent of the
# `bin` or `bin32` folder that holds FusionTsf.dll, or the DLL's own parent when the layout is
# not the installed one (the detector test uses a scratch layout under its run root).
function Get-FusionTsfVersionDirectory([string]$ModulePath) {
  $binDir = Split-Path -Parent $ModulePath
  if ((Split-Path -Leaf $binDir) -in 'bin','bin32') { return (Split-Path -Parent $binDir) }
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
    $key = $module.Pid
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
    [Parameter(Mandatory = $true)]$Entries,
    [ref]$CopyStarted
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
      # Even the first failed copy may have written part of a file.
      if ($CopyStarted) { $CopyStarted.Value = $true }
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
    if ($CopyStarted) { $CopyStarted.Value = $true }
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
  foreach ($module in (Get-FusionLoadedModuleInventory).Modules) {
    if ($module.FileName.Equals($Path, [StringComparison]::OrdinalIgnoreCase)) {
      $pids += $module.Pid
      $names += "$($module.ProcessName)($($module.Pid))"
    }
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
  param([int]$TimeoutMs = $script:FusionOrderlyStopMs, [string]$InstallRoot = '', [int[]]$Pids = @())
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
# prevents an intentional stop from triggering automatic recovery.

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
