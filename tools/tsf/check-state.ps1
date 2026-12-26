# Read-only Stage 2.5 development registration inventory (64-bit PowerShell).
$ErrorActionPreference = 'Stop'
# In the ZIP this script is in tools/ and the inventory is at package root.
$inventory = if ((Split-Path $PSScriptRoot -Leaf) -eq 'tsf') { '..\package\host-state.ps1' } else { '..\host-state.ps1' }
. (Join-Path $PSScriptRoot $inventory)
[ordered]@{
  Registration = (Get-FusionRegistrationSnapshot).Registration
  UserInput = Get-FusionUserInputState
} | ConvertTo-Json -Depth 6
Write-Host 'Effective COM lookup prefers HKCU override; active profile is queried with FusionTsfProfile query.'
