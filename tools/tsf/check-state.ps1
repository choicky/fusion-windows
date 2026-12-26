# Read-only Stage 2.5 development registration inventory (64-bit PowerShell).
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\package\host-state.ps1')
[ordered]@{
  Registration = @(Get-FusionRegistrationState)
  UserInput = Get-FusionUserInputState
} | ConvertTo-Json -Depth 6
Write-Host 'Effective COM lookup prefers HKCU override; active profile is queried with FusionTsfProfile query.'
