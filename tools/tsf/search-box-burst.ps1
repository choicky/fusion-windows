# search-box-burst.ps1 -- R55 A8 desktop test tool.
#
# This script types on the OWNER'S DESKTOP through SendInput. Nothing in
# FusionTsf / FusionHost calls it; architecture section 7.4 (no SendInput,
# PostMessage or synthesized WM_CHAR replay in product code) is unchanged.
# Run it only with owner consent. It never installs, registers or unregisters
# anything, and it never touches %APPDATA%\Fcitx5.
#
# Reuse note: tools/tsf/check-state.ps1 is a read-only 64-bit registration
# inventory. It has no input or foreground-window helpers, so nothing there
# fits this path; this tool defines its own SendInput primitives below.
#
# Usage: powershell -File search-box-burst.ps1 [-OutDir <dir>] [-SkipEndProcess]
# Output: a copy of the newest SearchHost TIP log plus the R55 line counts.
#
# -SkipEndProcess reuses the already-running SearchHost.exe instead of ending a
# stuck one. A freshly restarted pid can take longer than Win+S to build its box
# window; the foreground gate then refuses to type (never type into a wrong
# window). Reusing a pid that the OS has already settled is how the burst is
# attributed cleanly. The default path still ends a stuck SearchHost.exe first,
# as the R55 A6 procedure requires.
# The KEY_ARRIVAL baseline/now/this-run line proves the SendInput burst was
# really seen by the TIP even when a reused pid keeps appending to an old log.

param(
    [string]$OutDir = 'C:\Users\choicky\worktmp\fusion-windows\search-box-burst',
    [switch]$SkipEndProcess
)

$ErrorActionPreference = 'Stop'
if ([IntPtr]::Size -ne 8) { throw 'This test tool requires 64-bit PowerShell.' }

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class R55Input {
    [StructLayout(LayoutKind.Sequential)]
    public struct KEYBDINPUT {
        public ushort wVk;
        public ushort wScan;
        public uint dwFlags;
        public uint time;
        public IntPtr dwExtraInfo;
    }

    // x64: uint type + 4 bytes padding + 24-byte KEYBDINPUT union member,
    // padded to the 40-byte INPUT that user32 expects. See the 64-bit guard above.
    [StructLayout(LayoutKind.Explicit, Size = 40)]
    public struct INPUT {
        [FieldOffset(0)] public uint type;
        [FieldOffset(8)] public KEYBDINPUT ki;
    }

    [DllImport("user32.dll", SetLastError = true)]
    public static extern uint SendInput(uint nInputs, INPUT[] pInputs, int cbSize);

    [DllImport("user32.dll")]
    public static extern IntPtr GetForegroundWindow();

    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint processId);

    [DllImport("user32.dll")]
    public static extern uint MapVirtualKeyExW(uint uCode, uint uMapType, IntPtr layout);

    [DllImport("user32.dll")]
    public static extern IntPtr GetKeyboardLayout(uint threadId);
}
'@

$INPUT_KEYBOARD = 1
$KEYEVENTF_KEYUP = 0x0002
$KEYEVENTF_SCANCODE = 0x0008
$KEYEVENTF_EXTENDEDKEY = 0x0001
$VK_LWIN = 0x5B
$VK_SHIFT = 0x10
$VK_S = 0x53
$VK_BACK = 0x08
$VK_ESCAPE = 0x1B
# Upper-case virtual-key codes; with no Shift held these produce "excel".
$VK_E = 0x45
$VK_X = 0x58
$VK_C = 0x43
$VK_L = 0x4C
$WORD = @($VK_E, $VK_X, $VK_C, $VK_E, $VK_L)

function Send-Vk {
    param([uint16]$Vk, [switch]$Up)
    [uint32]$foregroundPid = 0
    $thread = [R55Input]::GetWindowThreadProcessId(
        [R55Input]::GetForegroundWindow(), [ref]$foregroundPid)
    $layout = [R55Input]::GetKeyboardLayout($thread)
    $scan = [R55Input]::MapVirtualKeyExW($Vk, 4, $layout)
    if ($scan -eq 0) { throw ('No scan code for vk=0x{0:X2}' -f $Vk) }
    # KEYBDINPUT is a value type. Assign the populated struct as a whole:
    # writes through $one.ki would only change a temporary copy.
    $keyboard = [R55Input+KEYBDINPUT]::new()
    $keyboard.wScan = [uint16]($scan -band 0xFF)
    $keyboard.dwFlags = $KEYEVENTF_SCANCODE
    if (($scan -band 0xFF00) -eq 0xE000) {
        $keyboard.dwFlags = $keyboard.dwFlags -bor $KEYEVENTF_EXTENDEDKEY
    }
    if ($Up) { $keyboard.dwFlags = $keyboard.dwFlags -bor $KEYEVENTF_KEYUP }
    $one = [R55Input+INPUT]::new()
    $one.type = $INPUT_KEYBOARD
    $one.ki = $keyboard
    $size = [Runtime.InteropServices.Marshal]::SizeOf($one)
    $sent = [R55Input]::SendInput(1, [R55Input+INPUT[]]@($one), $size)
    if ($sent -ne 1) {
        throw ("SendInput failed for vk=0x{0:X2} up={1} win32={2}" -f $Vk, [bool]$Up,
               [Runtime.InteropServices.Marshal]::GetLastWin32Error())
    }
}

function Send-Tap {
    param([uint16]$Vk)
    Send-Vk -Vk $Vk
    Start-Sleep -Milliseconds 25
    Send-Vk -Vk $Vk -Up
    Start-Sleep -Milliseconds 25
}

function Get-ForegroundProcessName {
    $hwnd = [R55Input]::GetForegroundWindow()
    if ($hwnd -eq [IntPtr]::Zero) { return '<no foreground window>' }
    [uint32]$processId = 0
    [void][R55Input]::GetWindowThreadProcessId($hwnd, [ref]$processId)
    if ($processId -eq 0) { return '<no process id>' }
    $proc = Get-Process -Id $processId -ErrorAction SilentlyContinue
    if ($null -eq $proc) { return "<pid $processId exited>" }
    return $proc.ProcessName
}

function Get-LiveLogLength {
    param([string]$Path)
    # SearchHost keeps its append handle open. Directory enumeration can return
    # an old size until the writer closes; query the file through a read handle.
    $stream = [IO.File]::Open($Path, [IO.FileMode]::Open, [IO.FileAccess]::Read,
                             [IO.FileShare]::ReadWrite)
    try { return $stream.Length } finally { $stream.Dispose() }
}

# The gate is checked before the first key and before each burst segment: a
# desktop window can steal focus within a second on this machine, and the tool
# must never type into a window that is not SearchHost.exe.
function Assert-SearchHostForeground {
    param([string]$Stage)
    $name = Get-ForegroundProcessName
    if ($name -ne 'SearchHost') {
        throw ("Foreground window left SearchHost.exe before {0} (now '{1}'); refusing to type further." -f
               $Stage, $name)
    }
}

function Open-SearchBox {
    # Win+S is a toggle. A previous attempt (or the OS itself) may already have
    # handed the foreground to the box; sending Win+S again would close it.
    if ((Get-ForegroundProcessName) -eq 'SearchHost') { return $true }
    Send-Vk -Vk $VK_LWIN
    Start-Sleep -Milliseconds 150
    Send-Vk -Vk $VK_S
    Start-Sleep -Milliseconds 80
    Send-Vk -Vk $VK_S -Up
    Start-Sleep -Milliseconds 80
    Send-Vk -Vk $VK_LWIN -Up
    # Poll tightly: the search box may hold the foreground for only a moment.
    # A freshly restarted SearchHost can take a few seconds to build its window.
    $limit = (Get-Date).AddSeconds(5)
    do {
        if ((Get-ForegroundProcessName) -eq 'SearchHost') { return $true }
        Start-Sleep -Milliseconds 100
    } while ((Get-Date) -lt $limit)
    return $false
}

$acDir = Join-Path $env:LOCALAPPDATA 'Packages\microsoftwindows.client.cbs_cw5n1h2txyewy\AC\fusion-tsf'
if (-not (Test-Path -LiteralPath $acDir)) { throw "SearchHost AC log folder not found: $acDir" }
if (-not (Test-Path -LiteralPath $OutDir)) { New-Item -ItemType Directory -Path $OutDir -Force | Out-Null }

# The owner's SearchHost context is stuck. End it; Windows restarts the process
# with a fresh pid and therefore a fresh TIP log. Wait for the restart before
# asking Win+S to open the box, otherwise the box is not ready to take focus.
if ($SkipEndProcess) {
    Write-Host 'R55 A6: -SkipEndProcess given; using the already-running SearchHost.exe.'
} else {
    $stuck = @(Get-Process -Name SearchHost -ErrorAction SilentlyContinue)
    Write-Host ("R55 A6: ending {0} SearchHost.exe process(es) before the run." -f $stuck.Count)
    foreach ($p in $stuck) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
    $restartDeadline = (Get-Date).AddSeconds(20)
    do { Start-Sleep -Milliseconds 300 } while (
        (Get-Date) -lt $restartDeadline -and
        @(Get-Process -Name SearchHost -ErrorAction SilentlyContinue).Count -eq 0
    )
    Start-Sleep -Seconds 2
    $restarted = @(Get-Process -Name SearchHost -ErrorAction SilentlyContinue | Select-Object -First 1)
    Write-Host ("R55 A6: SearchHost.exe restarted (pid {0})." -f $(if ($restarted.Count) { $restarted[0].Id } else { 'none' }))
    # A freshly restarted SearchHost needs time to build the box window. Poll
    # the foreground: if the OS restored the box by itself we must NOT send the
    # Win+S toggle at all (that would close it). If it is still not up, the
    # single toggle below handles it.
    $readyDeadline = (Get-Date).AddSeconds(8)
    do {
        if ((Get-ForegroundProcessName) -eq 'SearchHost') { break }
        Start-Sleep -Milliseconds 400
    } while ((Get-Date) -lt $readyDeadline)
}

# Baseline sizes AND key counts so the copied log is the one this run actually
# grew, not merely the newest pid (SearchHost can spawn a 0-byte stub alongside
# the logging one). The key-count baseline also proves the SendInput burst was
# really seen by the TIP even when a reused pid keeps appending to an old log.
$beforeSizes = @{}
$beforeKeys = @{}
foreach ($log in @(Get-ChildItem -LiteralPath $acDir -Filter 'fusion-tsf-*.log' -File)) {
    $beforeSizes[$log.Name] = Get-LiveLogLength -Path $log.FullName
    $beforeKeys[$log.Name] = @(Select-String -LiteralPath $log.FullName -Pattern 'KEY_ARRIVAL' -SimpleMatch).Count
}

# Win+S is a toggle: send it ONCE. If the box needs longer to claim the
# foreground after a restart, just re-probe the foreground; re-sending the
# toggle would close the very box we are waiting for. Open-SearchBox already
# short-circuits when SearchHost is foreground (e.g. the OS opened it for us).
$foreground = $null
Write-Host 'R55 A6: sending Win+S once (toggle; no retry).'
if (Open-SearchBox) { $foreground = 'SearchHost' }
if ($foreground -ne 'SearchHost') {
    Start-Sleep -Milliseconds 800
    if ((Get-ForegroundProcessName) -eq 'SearchHost') { $foreground = 'SearchHost' }
}
Write-Host ("R55 A6: foreground process = {0}" -f $foreground)
if ($foreground -ne 'SearchHost') {
    $hosts = @(Get-Process -Name SearchHost -ErrorAction SilentlyContinue)
    foreach ($h in $hosts) { Write-Host ("  SearchHost pid={0} title='{1}'" -f $h.Id, $h.MainWindowTitle) }
    if ($hosts.Count -eq 0) { Write-Host '  (no SearchHost.exe process is running)' }
    throw "Foreground window does not belong to SearchHost.exe (got '$foreground'); refusing to type."
}

# Shift toggles to English, then the burst the owner reported. Kept short so it
# fits the foreground window this desktop leaves for the search box.
Write-Host 'R55 A6: typing Shift, excel, Backspace, excel, Escape.'
Assert-SearchHostForeground -Stage 'Shift'
Send-Tap -Vk $VK_SHIFT
Assert-SearchHostForeground -Stage 'first excel'
foreach ($vk in $WORD) { Send-Tap -Vk $vk }
Assert-SearchHostForeground -Stage 'Backspace'
Send-Tap -Vk $VK_BACK
Assert-SearchHostForeground -Stage 'second excel'
foreach ($vk in $WORD) { Send-Tap -Vk $vk }
Assert-SearchHostForeground -Stage 'Escape'
Send-Tap -Vk $VK_ESCAPE
Start-Sleep -Seconds 2

# Copy the newest SearchHost TIP log written by this run.
# SearchHost may spawn more than one process for a single box; the newest pid
# can be a 0-byte stub while the TIP logs into another pid. Prefer the log that
# grew the most during this run, then fall back to the largest non-empty one.
$grown = @(Get-ChildItem -LiteralPath $acDir -Filter 'fusion-tsf-*.log' -File |
           ForEach-Object {
               $was = if ($beforeSizes.ContainsKey($_.Name)) { $beforeSizes[$_.Name] } else { 0 }
               $size = Get-LiveLogLength -Path $_.FullName
               [pscustomobject]@{ File = $_; Grew = $size - $was; Size = $size }
           } | Sort-Object Grew -Descending)
foreach ($g in $grown) {
    Write-Host ("  log candidate {0}: grew {1} bytes, total {2}" -f $g.File.Name, $g.Grew, $g.Size)
}
$candidates = @($grown | Where-Object { $_.Grew -gt 0 } | ForEach-Object { $_.File })
if ($candidates.Count -eq 0) {
    throw "No SearchHost TIP log grew during this run in $acDir."
}
$newest = $candidates[0]
$copy = Join-Path $OutDir $newest.Name
Copy-Item -LiteralPath $newest.FullName -Destination $copy -Force
Write-Host ("R55 A6: newest TIP log = {0} ({1} bytes), copied to {2}" -f
            $newest.Name, (Get-LiveLogLength -Path $copy), $copy)

$allLines = @(Get-Content -LiteralPath $copy)
$keysBefore = if ($beforeKeys.ContainsKey($newest.Name)) { $beforeKeys[$newest.Name] } else { 0 }
$keysNow = @($allLines | Where-Object { $_ -match '\bKEY_ARRIVAL\b' }).Count
Write-Host ("R55 A6: KEY_ARRIVAL baseline={0} now={1} this-run={2}" -f
            $keysBefore, $keysNow, ($keysNow - $keysBefore))
$offset = if ($beforeSizes.ContainsKey($newest.Name)) { $beforeSizes[$newest.Name] } else { 0 }
$stream = [IO.File]::OpenRead($copy)
try {
    $stream.Position = $offset
    $reader = [IO.StreamReader]::new($stream)
    $lines = $reader.ReadToEnd() -split '\r?\n'
} finally {
    $stream.Dispose()
}
$classifications = @($lines | Where-Object { $_ -match '\bCLASSIFY\b' })
$modifierStates = @($classifications | ForEach-Object {
    if ($_ -match 'ctrl=\d+ alt=\d+ win=\d+') { $Matches[0] }
} | Group-Object | ForEach-Object { '{0} ({1})' -f $_.Name, $_.Count })
Write-Host ("R55 A8: CLASSIFY modifiers this run = {0}" -f ($modifierStates -join ', '))
$characters = @($classifications | Where-Object { $_ -match '\bCLASSIFY type=0\b' }).Count
$letters = 2 * $WORD.Count
Write-Host ("R55 A8: CLASSIFY type=0 this run = {0}, letters typed = {1}" -f $characters, $letters)
$labels = @('EFFECT_APPLIED', 'EFFECT_HOST_MODIFIED', 'STATE_HOST_MODIFIED',
            'EFFECT_INDETERMINATE', 'STATE_INDETERMINATE', 'CANCELLED_RECOVERY',
            'RECOVERY_SETTLED', 'RECOVERY_LOST')
$counts = [ordered]@{}
foreach ($label in $labels) {
    $counts[$label] = @($lines | Where-Object { $_ -match "\b$label\b" }).Count
}
$counts['*_HOST_MODIFIED'] = $counts['EFFECT_HOST_MODIFIED'] + $counts['STATE_HOST_MODIFIED']

Write-Host 'R55 A8: counts for this run'
foreach ($label in @('EFFECT_APPLIED', '*_HOST_MODIFIED', 'EFFECT_INDETERMINATE',
                     'STATE_INDETERMINATE', 'CANCELLED_RECOVERY', 'RECOVERY_SETTLED',
                     'RECOVERY_LOST')) {
    Write-Host ("  {0,-24} {1}" -f $label, $counts[$label])
}
if ($characters -lt $letters) {
    throw "The TIP classified only $characters of $letters letters as character keys."
}
