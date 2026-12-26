# Run separately with Windows PowerShell. No installed helper, task, marker or Host.
$ErrorActionPreference = 'Stop'
$source = Get-Content (Join-Path $PSScriptRoot '..\FusionSettings.App\Services\InstalledBackupHost.cs') -Raw
$control = ($source -split '"""')[1]
$control = $control.Replace(". (Join-Path " + '$PWD' + " 'host-state.ps1')", '')
$control = $control.Replace('FusionHost-restart-', ('BackupTest-' + [guid]::NewGuid().ToString('N')))
$control = $control.Replace('Start-ScheduledTask', 'Start-DummyTask')
if ($control -match 'host-state|Local\\FusionHost|ScheduledTask -TaskName') { throw 'Unsafe test scope' }

$mock = @'
$ProgressPreference = 'SilentlyContinue'
$script:running = $true
$script:marker = $false
$script:delay = 0
function Get-FusionScheduledTask {
    $account = switch ($case) {
        'short' { $me.Name.Split('\')[-1] }
        'sid' { $me.User.Value }
        'other' { 'S-1-5-18' }
        'unknown' { 'S-9-invalid' }
        default { $me.Name }
    }
    $state = 'Ready'
    if ($script:running) { $state = 'Running' }
    elseif ($script:delay -gt 0) { $script:delay--; $state = 'Running' }
    [pscustomobject]@{
        Execute = if ($case -eq 'short') { '"' + $exe + '"' } else { $exe }
        Arguments = ''; UserId = $account; RunLevel = 'Limited'; State = $state
    }
}
function Start-FusionRestartMarker {
    $script:marker = $true
    # Use a dummy object instead of creating or deleting any marker.
    'test-marker'
}
function Get-Item([string]$LiteralPath) {
    if ($LiteralPath -ne 'test-marker') { throw 'marker' }
    [pscustomobject]@{ LastWriteTimeUtc = [DateTime]::UtcNow }
}
function Clear-FusionRestartMarker { $script:marker = $false }
function Get-FusionHostState {
    if ($script:running) {
        [pscustomobject]@{ Id = 77; Path = $exe; User = $me.Name; SessionId = $session; Integrity = 'medium' }
    }
}
function Get-Process([int]$Id) {
    if ($Id -eq $PID) { return [pscustomobject]@{ SessionId = 0 } }
    if ($Id -ne 77) { throw 'unexpected process' }
    $fake = [pscustomobject]@{ Handle = 1; HasExited = $true; ExitCode = [int]($case -eq 'nonzero') }
    $fake | Add-Member -MemberType ScriptMethod -Name Dispose -Value {}
    return $fake
}
function Start-DummyTask {
    param($TaskName)
    if (!$script:marker -or $script:running -or $TaskName -ne 'FusionHost') { throw 'unsafe start' }
    $script:running = $true
}
function Stop-FusionHostOrderly {
    param($Pids)
    if (!$script:marker -or $Pids[0] -ne 77) { throw 'scope' }
    if ($case -eq 'lost') { exit 7 }
    $script:running = $case -eq 'alive'
    if ($case -eq 'delayed') { $script:delay = 20 }
    [pscustomobject]@{ Found = $true; Signalled = $true; Exited = $case -notin 'late','alive' }
}
'@

function Probe([string]$Name, [string[]]$Commands, [string]$Expected, [int]$Exit = 0) {
    $scriptText = ("`$case = '$Name'") + [Environment]::NewLine + $mock +
        [Environment]::NewLine + $control + [Environment]::NewLine + 'if ($script:marker) {exit 8}'
    $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($scriptText))
    $ErrorActionPreference = 'Continue'
    $results = $Commands | powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -EncodedCommand $encoded 2>$null
    if ($LASTEXITCODE -ne $Exit -or ($results -join ',') -ne $Expected) { throw "Failed control case $Name" }
    Write-Output "PASS $Name"
}
foreach ($name in 'short','long','sid') { Probe $name @('stop','start','check') 'stopped,started,running' }
foreach ($name in 'other','unknown') { Probe $name @('check') '' 1 }
foreach ($name in 'late','nonzero','delayed') { Probe $name @('stop','start') 'unknown,started' }
Probe 'alive' @('stop','start') 'unknown,running'
Probe 'lost' @('stop') '' 7
