# Exercise the installer's stop-to-copy block and its failure guard only.
# No installer invocation, task service, real processes, marker or installed files.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2
$source = Get-Content (Join-Path $PSScriptRoot '..\install.ps1') -Raw
$first = $source.IndexOf('$currentStep = ''tray''')
$last = $source.IndexOf('$currentStep = ''register''', $first)
$upgrade = [scriptblock]::Create($source.Substring($first, $last - $first))
$recover = {}
if ($source.Contains('function Restore-Upgrade')) {
  $first = $source.IndexOf('function Get-UpgradeHost')
  $last = $source.IndexOf('$transcriptStarted =', $first)
  . ([scriptblock]::Create($source.Substring($first, $last - $first)))
  $first = $source.IndexOf('if (!$copyStarted')
  $last = $source.IndexOf('exit 1', $first)
  $recover = [scriptblock]::Create($source.Substring($first, $last - $first))
}
$installRoot = 'C:\Fixture'
$versionDir = "$installRoot\new"
$PackageDir = 'C:\source'
$entries = @()
$taskName = 'FusionHost'
$trayTaskName = 'FusionTray'
$user = 'fixture'
$sessionId = 1
$installed = @{ Id=11; User=$user; SessionId=1; Path="$installRoot\old\bin\FusionHost.exe" }
$icon = [pscustomobject]@{ Id=12; Verified=$true; Path="$installRoot\old\bin\FusionTray.exe" }
$foreign = @{ Id=13; User=$user; SessionId=1; Path='C:\test\FusionHost.exe' }

function Write-Step {}
function Start-FusionRestartMarker { 'fixture' }
function Get-FusionTrayState { if ($state.Tray) { $icon } }
function Get-FusionHostState { $state.Hosts }
function Test-UpgradeIntegrity { $fault -ne 'high' }
function Stop-FusionTray {
  $found = $state.Tray
  $state.Tray = $false
  @{ Found=$found; Requested=$found; Forced=$false; Exited=$true; Pids=@(12); WaitedMs=0; Untouched=@() }
}
function Stop-FusionHostOrderly([string]$InstallRoot, [int[]]$Pids) {
  $targets = @($state.Hosts | Where-Object {
    (!$InstallRoot -or ($_.Path -and $_.Path.StartsWith($InstallRoot))) -and (!$Pids -or $Pids -contains $_.Id)
  })
  $state.Wait = @($targets | ForEach-Object Id) -join ','
  if ($fault -ne 'timeout') { $state.Hosts = @($state.Hosts | Where-Object Id -ne 11) }
  @{ Found=[bool]$targets.Count; Signalled=$true; EventName='fixture'; WaitedMs=0; Error=''
     Pids=@($targets | ForEach-Object Id); Exited=!($targets.Count -and ($state.Wait -ne '11' -or $fault -eq 'timeout')) }
}
function Get-ScheduledTask($TaskName, $TaskPath) {
  if ($TaskPath -ne '\') { throw 'wrong task folder' }
  $path = if ($TaskName -eq 'FusionHost') { $installed.Path } else { $icon.Path }
  $level = if ($fault -eq 'unsafe') { 'Highest' } else { 'Limited' }
  @{ State='Ready'; Actions=@(@{ Execute=$path; Arguments='' })
     Principal=@{ UserId=[Security.Principal.WindowsIdentity]::GetCurrent().User.Value
                  RunLevel=$level; LogonType='Interactive' } }
}
function Start-ScheduledTask($TaskName, $TaskPath) {
  if ($TaskPath -ne '\') { throw 'wrong task folder' }
  $state.Starts += $TaskName
  if ($TaskName -eq 'FusionHost') {
    if ($fault -eq 'restart') { throw 'restart' }
    $state.Hosts += [pscustomobject]$installed
  } else { $state.Tray = $true }
}
function New-Item { if ($fault -in 'before','restart','unsafe','high') { throw 'before' } }
function Copy-FusionPackageFiles([ref]$CopyStarted) {
  if ($CopyStarted) { $CopyStarted.Value = $true }
  if ($fault -eq 'after') { throw 'after' }
  @{ Failure=$null; Copied=1; Skipped=0; Files=1 }
}

function Case($name, $hosts, $trayRunning, $wait, $fault='', $starts='', $result='') {
  $state = @{ Hosts=@($hosts | ForEach-Object { [pscustomobject]$_ }); Tray=$trayRunning; Wait=''; Starts=@() }
  $oldHosts = $oldTrays = @()
  $stop = $tray = $null
  $copyStarted = $false
  $StaleTsfReportPath = Join-Path $env:TEMP ([guid]::NewGuid().ToString())
  $failed = ''
  $code = ''
  try { . $upgrade }
  catch {
    $failed = $currentStep
    . $recover
    if (Test-Path "$StaleTsfReportPath.recovery") {
      $code = [IO.File]::ReadAllText("$StaleTsfReportPath.recovery")
      [IO.File]::Delete("$StaleTsfReportPath.recovery")
    }
  }
  $step = if (!$fault) { '' } elseif ($fault -eq 'timeout') { 'stop' } else { 'copy' }
  if ($state.Wait -ne $wait -or $failed -ne $step -or ($state.Starts -join ',') -ne $starts -or $code -ne $result) {
    throw "$name failed: waited=$($state.Wait) step=$failed started=$($state.Starts) result=$code"
  }
  Write-Host "upgrade OK: $name"
}

Case 'installed alone' @($installed) $false '11'
Case 'installed beside test' @($installed,$foreign) $false '11'
Case 'foreign alone' @($foreign) $false ''
foreach ($kind in 'prefix','unreadable','session','user') {
  $other = $installed.Clone()
  $other.Id = 14
  switch ($kind) {
    prefix { $other.Path = "$installRoot-other\old\bin\FusionHost.exe" }
    unreadable { $other.Path = $null }
    session { $other.SessionId = 2 }
    user { $other.User = 'other' }
  }
  Case $kind @($other) $false ''
}
Case 'still running' @($installed) $true '11' timeout FusionTray stop-unknown
Case 'both' @($installed) $true '11' before 'FusionHost,FusionTray' running
Case 'Host only' @($installed) $false '11' before FusionHost running
Case 'tray only' @() $true '' before FusionTray running
Case 'neither' @() $false '' before '' idle
Case 'restart failure' @($installed) $true '11' restart 'FusionHost,FusionTray' unknown
Case 'wrong principal level' @($installed) $false '11' unsafe '' unknown
Case 'wrong process level' @($installed) $false '11' high FusionHost unknown
Case 'after copy' @($installed) $true '11' after
