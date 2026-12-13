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
      $inUse = Test-DirectoryInUse -Path $directory.FullName
      if ($inUse.InUse) {
        $kept += $directory.Name
        Write-Host ("  kept {0}: in use by {1}" -f $directory.Name, ($inUse.Names -join ', ')) -ForegroundColor Yellow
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
