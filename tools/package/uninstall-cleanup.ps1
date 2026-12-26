# The cleanup phases of uninstall.ps1. The entry point owns the operation order,
# elevation, real roots, process stop, scheduler and Windows language-list changes.

# Input: literal paths for the machine TIP and COM registration keys selected by
# the caller. Missing keys are skipped. Logs each deletion and returns no data.
# Registry errors propagate with the uninstall script's Stop error preference.
function Remove-FusionUninstallRegistrationKeys {
  param([Parameter(Mandatory = $true)][string[]]$Keys)

  foreach ($key in $Keys) {
    if (Test-Path -LiteralPath $key) {
      Remove-Item -LiteralPath $key -Recurse -Force
      Write-Host "  removed $key"
    }
  }
}

function Remove-FusionMachineClass($Roots, [string]$Arch, [string]$Dll) {
  $location = Get-FusionClassLocation $roots.HklmClasses $arch
  $machine = [Microsoft.Win32.RegistryKey]::OpenBaseKey($location.Hive, $location.View)
  try {
    $remaining = Get-FusionClass $roots.HklmClasses $arch
    if ($remaining -and (!$remaining.Dll -or $remaining.Dll -eq $dll)) {
      $machine.DeleteSubKeyTree($location.Path, $false)
    }
  } finally { $machine.Dispose() }
  if (Get-FusionClass $roots.HklmClasses $arch) { throw "unregister-$arch left a machine class" }
}

# Decide ownership before attempting removal. A failure must neither suppress
# shared cleanup nor prevent the other architecture from being processed.
function Remove-FusionTipClasses([string]$InstallRoot, [string]$Base = '') {
  $owned64 = $false
  $prefix = [IO.Path]::GetFullPath($InstallRoot).TrimEnd('\') + '\'
  foreach ($arch in 'x86','x64') {
    try {
      $roots = Get-FusionRegistrationRoots -Base $Base -Arch $arch
      $state = Get-FusionEffectiveDll -Roots $roots
      if ($state.HkcuKey) {
        Write-Warning "$arch per-user class left untouched ($($state.HkcuDll)). See fusion-controller docs/windows-daily-use.md#1-install-upgrade-uninstall"
      }
      $dll = $state.HklmDll
      if (!$dll) {
        # A previous run may already have removed the x64 server, then
        # failed on the shared machine TIP key.
        if ($arch -eq 'x64' -and !(Get-FusionClass $roots.HklmClasses $arch)) {
          $owned64 = Test-Path -LiteralPath (Join-Path $roots.HklmTip $state.Clsid)
        }
        continue
      }
      if (![IO.Path]::IsPathRooted($dll) -or
          ![IO.Path]::GetFullPath($dll).StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) {
        Write-Warning "$arch machine registration points elsewhere ($dll), left untouched"
        continue
      }
      if ($arch -eq 'x64') { $owned64 = $true }
      Write-Host "Unregistering $arch class"
      if (Test-Path -LiteralPath $dll -PathType Leaf) {
        $result = Invoke-PackageScript -ScriptPath (Join-Path $PSScriptRoot 'tools\unregister.ps1') `
          -Parameters @{ DllPath = $dll; Arch = $arch }
        if (!$result.Ok) { Write-Warning "unregister-$arch failed, checking residual class" }
      }
      Remove-FusionMachineClass $roots $arch $dll
    } catch { Write-Warning "Incomplete removal ($arch): $($_.Exception.Message)" }
  }
  return $owned64
}

function Remove-FusionTipRegistration([string]$InstallRoot, [string]$Base = '') {
  if (!(Remove-FusionTipClasses $InstallRoot $Base)) { return }
  $roots = Get-FusionRegistrationRoots -Base $Base
  $shared = Join-Path $roots.HklmTip (Get-FusionTsfIdentity).Clsid
  try { Remove-FusionUninstallRegistrationKeys -Keys @($shared) }
  catch { Write-Warning "Incomplete removal (shared TIP): $($_.Exception.Message)" }
  try {
    if ((Test-FusionSessionUser) -eq $true) {
      $userInput = Remove-FusionUserInputState -TipRoot $roots.HkcuTip
      Write-Host "  User TIP removed=$($userInput.TipKeyRemoved); 0804 list entry removed=$($userInput.LanguageTipRemoved)"
      if ($userInput.Warning) { Write-Warning $userInput.Warning }
    } else { Write-Warning 'Session user differs or is unknown. Personal cleanup skipped.' }
  } catch { Write-Warning 'Incomplete user registration cleanup.' }
}

# Inputs: install root and optional version name. Returns the removed and kept
# version names. A loaded or undeletable version is reported as kept. Other
# errors, such as inability to enumerate the root, propagate to the caller.
# Requires Test-DirectoryInUse from host-state.ps1.
function Remove-FusionUninstallVersions {
  param([Parameter(Mandatory = $true)][string]$InstallRoot, [string]$Version = '')

  $removed = @()
  $kept = @()
  if (Test-Path -LiteralPath $installRoot) {
    foreach ($directory in @(Get-ChildItem -LiteralPath $installRoot -Directory)) {
      if ($Version -and $directory.Name -ne $Version) { continue }
      $inUse = Test-DirectoryInUse -Path $directory.FullName -BeforeRemoval
      if ($inUse.InUse) {
        $kept += $directory.Name
        Write-Host ("  kept {0}: in use by {1}" -f $directory.Name, $(if ($inUse.Names.Count) { $inUse.Names -join ', ' } else { 'TIP file unavailable for exclusive access' })) -ForegroundColor Yellow
        continue
      }
      try {
        Remove-Item -LiteralPath $directory.FullName -Recurse -Force -ErrorAction Stop
        $removed += $directory.Name
        Write-Host "  removed $($directory.Name)"
      } catch {
        $kept += $directory.Name
        Write-Host "  kept $($directory.Name): $($_.Exception.Message.Trim())" -ForegroundColor Yellow
      }
    }
    if (@(Get-ChildItem -LiteralPath $installRoot -Force).Count -eq 0) {
      Remove-Item -LiteralPath $installRoot -Force
      Write-Host "  removed empty $installRoot"
    } elseif (-not $Version) {
      Write-Host "  $installRoot is not empty; kept" -ForegroundColor Yellow
    }
  }
  if ($kept.Count -gt 0) {
    Write-Host '  A directory a process still holds is left for a later install/uninstall; close the applications that loaded the DLL.' -ForegroundColor Yellow
  }
  return [pscustomobject]@{ Removed = $removed; Kept = $kept }
}

# Inputs: roaming and local profile roots, opt-in switch, and the roaming path
# to display when retaining data. Logs each decision and returns no data.
# Removal errors propagate with the uninstall script's Stop error preference.
function Invoke-FusionUninstallUserData {
  param(
    [string]$AppData,
    [string]$LocalAppData,
    [switch]$RemoveUserData,
    [string]$DisplayRoamingAppData = [Environment]::GetFolderPath('ApplicationData')
  )

  if ($RemoveUserData) {
    foreach ($path in @((Join-Path $AppData 'Fcitx5'), (Join-Path $LocalAppData 'Fcitx5'))) {
      if (Test-Path -LiteralPath $path) {
        Write-Host "  removing $path"
        Remove-Item -LiteralPath $path -Recurse -Force
      } else {
        Write-Host "  absent $path"
      }
    }
  } else {
    Write-Host '  kept %APPDATA%\Fcitx5 (U1: uninstall keeps user data unless -RemoveUserData is given)'
    Write-Host "  $DisplayRoamingAppData\Fcitx5"
  }
}
