# Exercises the uninstall entry point's real cleanup helpers against disposable
# files and one HKCU\Software\FusionTest key. Never invokes the live uninstaller.
# PlantCleanupFailure locks the keep-data case's version directory fixture.
param(
  [Parameter(Mandatory = $true)][string]$WorkRoot,
  [switch]$PlantCleanupFailure
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
. (Join-Path $PSScriptRoot '..\host-state.ps1')
. (Join-Path $PSScriptRoot '..\uninstall-cleanup.ps1')

# The fixture locks a file in this process only. Do not inspect installed processes.
function Get-Process { [CmdletBinding()] param() [Diagnostics.Process]::GetCurrentProcess() }

function Assert-Case([bool]$Condition, [string]$Reason) {
  if (!$Condition) { throw $Reason }
}

function Test-UninstallCleanup {
  param([string]$Name, [switch]$RemoveData, [switch]$ExpectLockedVersion, [switch]$PlantLock)

  $id = 'uninstall-' + [guid]::NewGuid().ToString('N')
  $root = Join-Path $WorkRoot $id
  $reg = "HKCU:\Software\FusionTest\$id"
  $appData = Join-Path $root 'Roaming'
  $localData = Join-Path $root 'Local'
  $roamingFile = Join-Path $appData 'Fcitx5\user.dict'
  $localFile = Join-Path $localData 'Fcitx5\settings.json'
  $unrelatedFile = Join-Path $localData 'other-app.txt'
  $install = Join-Path $root 'install'
  $target = Join-Path $install '0.0.0-scratch'
  $binary = Join-Path $target 'placeholder.txt'
  $lock = $null
  $failures = [Collections.Generic.List[string]]::new()
  try {
    $null = New-Item -ItemType Directory -Path $root
    $null = New-Item -ItemType Directory -Path (Split-Path $roamingFile), (Split-Path $localFile), $target -Force
    foreach ($file in @($binary, $roamingFile, $localFile, $unrelatedFile)) {
      Set-Content -LiteralPath $file -Value 'scratch fixture' -Encoding Ascii
    }
    $roots = Get-FusionRegistrationRoots -Base $reg
    $clsid = (Get-FusionTsfIdentity).Clsid
    $machineTip = Join-Path $roots.HklmTip $clsid
    $machineCom = Join-Path $roots.HklmClasses "CLSID\$clsid"
    $userCom = Join-Path $roots.HkcuClasses "CLSID\$clsid"
    $null = New-Item -Path $machineTip, $machineCom, $userCom -Force
    Remove-FusionUninstallRegistrationKeys -Keys @($machineTip, $machineCom)
    Assert-Case (!(Test-Path -LiteralPath $machineTip) -and !(Test-Path -LiteralPath $machineCom)) 'scratch machine TIP and COM keys were not removed'
    Assert-Case (Test-Path -LiteralPath $userCom) 'scratch per-user COM state was removed'

    if ($ExpectLockedVersion -or $PlantLock) {
      $lock = [IO.File]::Open($binary, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::None)
    }
    $cleanup = Remove-FusionUninstallVersions -InstallRoot $install
    Invoke-FusionUninstallUserData -RemoveUserData:$RemoveData -AppData $appData -LocalAppData $localData -DisplayRoamingAppData $appData

    if ($ExpectLockedVersion) {
      Assert-Case ($cleanup.Kept.Count -eq 1 -and $cleanup.Kept[0] -eq '0.0.0-scratch' -and !$cleanup.Removed.Count) 'locked version was not reported as kept'
      Assert-Case (Test-Path -LiteralPath $binary) 'the locked file is missing'
    } else {
      Assert-Case ($cleanup.Removed.Count -eq 1 -and $cleanup.Removed[0] -eq '0.0.0-scratch' -and !$cleanup.Kept.Count) 'expected version removal but cleanup kept the version'
      Assert-Case (!(Test-Path -LiteralPath $install)) 'the empty install root was not removed'
    }

    foreach ($file in $roamingFile, $localFile) {
      $present = Test-Path -LiteralPath $file
      $directoryPresent = Test-Path -LiteralPath (Split-Path $file)
      Assert-Case ($present -ne $RemoveData.IsPresent -and $directoryPresent -ne $RemoveData.IsPresent) 'user data does not match the selected policy'
    }
    Assert-Case (Test-Path -LiteralPath $unrelatedFile) 'unrelated profile data was removed'
  } catch {
    $failures.Add($_.Exception.Message)
  } finally {
    if ($lock) { $lock.Dispose() }
    foreach ($path in $root, $reg) {
      try {
        if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Recurse -Force }
      } catch { $failures.Add($_.Exception.Message) }
    }
  }
  if ($failures.Count) {
    Write-Host ("FAIL {0} ({1})" -f $Name, ($failures -join ' | '))
    return $false
  }
  Write-Host "PASS $Name"
  return $true
}

$results = @(
  Test-UninstallCleanup -Name 'keep-data cleanup' -PlantLock:$PlantCleanupFailure
  Test-UninstallCleanup -Name 'remove-data cleanup' -RemoveData
  Test-UninstallCleanup -Name 'cleanup-failure retains locked version' -ExpectLockedVersion
)
if ($results -contains $false) { exit 1 }
