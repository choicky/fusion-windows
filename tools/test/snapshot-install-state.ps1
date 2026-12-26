# Inputs: none. Run in 64-bit Windows PowerShell as the signed-in user whose
# language list and profile should be checked.
# Output: one JSON snapshot of TIP/COM, effective DLL, version directories,
# language-list membership, HKCU TIP enablement, the FusionHost task and profile file counts/bytes.
# Does not open or hash profile files, inspect the running Host or change state.
# Missing roots are reported as absent. Directory links are not traversed.
# Filesystem/registry read errors fail the snapshot. Task/language-list queries
# retain the shared readers' handling of unavailable state.

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
$packageTools = Join-Path $PSScriptRoot '..\package'
. (Join-Path $packageTools 'host-state.ps1')

function Get-ProfileFileMetadata([string]$Root) {
  if (!(Test-Path -LiteralPath $Root)) {
    return [ordered]@{ Path = $Root; Exists = $false; Files = 0; Bytes = 0 }
  }
  $directory = Get-Item -LiteralPath $Root -Force
  if (!$directory.PSIsContainer -or ($directory.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
    throw "Cannot inventory profile root: $Root"
  }

  $directories = [Collections.Generic.Stack[string]]::new()
  $directories.Push($directory.FullName)
  $files = 0
  [long]$bytes = 0
  while ($directories.Count) {
    foreach ($entry in Get-ChildItem -LiteralPath $directories.Pop() -Force) {
      if (!$entry.PSIsContainer) {
        $files++
        $bytes += $entry.Length
      } elseif (!($entry.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        $directories.Push($entry.FullName)
      }
    }
  }
  return [ordered]@{ Path = $Root; Exists = $true; Files = $files; Bytes = $bytes }
}

$registration = & (Join-Path $packageTools 'host-diagnostics.ps1') -RegistrationOnly
if ($LASTEXITCODE -ne 0 -or !$registration) { throw 'Registration snapshot failed.' }
$installRoot = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'Fcitx5 Fusion'
$versions = @(
  if (Test-Path -LiteralPath $installRoot) {
    Get-ChildItem -LiteralPath $installRoot -Directory | Sort-Object Name | Select-Object -ExpandProperty Name
  }
)
$inputState = Get-FusionUserInputState

[ordered]@{
  Registration = @(Get-FusionRegistrationState)
  LanguageInventory = $inputState.LanguageList
  DefaultOverride = $inputState.Override
  UserProfiles = $inputState.Store
  EffectiveDll = $registration.EffectiveDll
  DllSource = $registration.Source
  InstallRoot = $installRoot
  VersionDirectories = $versions
  FusionTip = $inputState.FusionTip
  FusionTipListed = $inputState.FusionTipListed
  PerUserTip = [ordered]@{
    Language = '0x0804'
    TipKeyPresent = $inputState.TipKey
    LanguageProfileKeyPresent = $inputState.EnableKey
    EnableValue = $inputState.Enable
  }
  FusionHostTask = Get-FusionScheduledTask
  RoamingData = Get-ProfileFileMetadata (Join-Path $env:APPDATA 'Fcitx5')
  LocalData = Get-ProfileFileMetadata (Join-Path $env:LOCALAPPDATA 'Fcitx5')
} | ConvertTo-Json -Depth 6
