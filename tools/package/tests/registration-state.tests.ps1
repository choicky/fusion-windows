# Tooling test for the R57 registration helpers in host-state.ps1.
#
# Scratch root only: every key created, read or deleted here lives under
# HKCU:\Software\FusionTest\<run-id>. The real CLSID key, HKLM and CTF\TIP are
# never touched, even when a check fails. The scratch root and the backup
# directory are removed in finally.
#
# There is no PowerShell test framework in this repository. This file follows the
# tooling scripts' own pattern (plain result objects, Write-Host lines and an exit
# code); the scripts' non-installing modes (-VerifyOnly, -DryRun, -Status and the
# unelevated refusal) remain the existing tooling tests.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File registration-state.tests.ps1

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
. (Join-Path $PSScriptRoot '..\host-state.ps1')

$identity = Get-FusionTsfIdentity
$runId = 'r57-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff') + '-' + [Guid]::NewGuid().ToString('N').Substring(0, 8)
$scratch = "HKCU:\Software\FusionTest\$runId"
$roots = Get-FusionRegistrationRoots -Base $scratch
$backupDir = Join-Path $env:TEMP ("fusion-r57-test-" + [Guid]::NewGuid().ToString('N').Substring(0, 8))
$installedDll = Join-Path $scratch 'installed\FusionTsf.dll'
$foreignDll = Join-Path $scratch 'stage25\FusionTsf.dll'
$hostDiagnostics = Join-Path $PSScriptRoot '..\host-diagnostics.ps1'

$script:Failures = 0
$blocked = $null
function Assert-True {
  param([bool]$Condition, [string]$Message)
  if ($Condition) {
    Write-Host "PASS  $Message"
  } else {
    Write-Host "FAIL  $Message" -ForegroundColor Red
    $script:Failures++
  }
}
function Assert-Equal {
  param($Actual, $Expected, [string]$Message)
  Assert-True ($Actual -eq $Expected) ("{0} (expected '{1}', got '{2}')" -f $Message, $Expected, $Actual)
}
function Assert-Match {
  param([string]$Text, [string]$Pattern, [string]$Message)
  Assert-True ($Text -match $Pattern) $Message
}
function Set-ComRegistration([string]$ClassesRoot, [string]$Dll) {
  $key = Join-Path (Join-Path (Join-Path $ClassesRoot 'CLSID') $identity.Clsid) 'InprocServer32'
  New-Item -Path $key -Force | Out-Null
  Set-ItemProperty -LiteralPath $key -Name '(default)' -Value $Dll
}
function Remove-ComRegistration([string]$ClassesRoot) {
  $key = Join-Path (Join-Path $ClassesRoot 'CLSID') $identity.Clsid
  if (Test-Path -LiteralPath $key) { Remove-Item -LiteralPath $key -Recurse -Force }
}
function Get-StatusText {
  return ((& powershell.exe -NoProfile -ExecutionPolicy Bypass -File $hostDiagnostics `
        -Status -RegistrationRoot $scratch 2>&1) | Out-String)
}

if ($roots.HkcuClasses -eq 'HKCU:\SOFTWARE\Classes') {
  throw 'refusing to run: the scratch root would be the real user classes root'
}

try {
  # The machine class always names the installed DLL; only the per-user class varies.
  Set-ComRegistration $roots.HklmClasses $installedDll

  # --- 1. no per-user key: nothing changes ---------------------------------
  Remove-ComRegistration $roots.HkcuClasses
  $effective = Get-FusionEffectiveDll -Roots $roots
  Assert-Equal $effective.HkcuKey $false 'no HKCU key: HkcuKey is false'
  Assert-Equal $effective.EffectiveDll $installedDll 'no HKCU key: effective DLL is the machine DLL'
  Assert-Equal $effective.Source 'HKLM' 'no HKCU key: source is HKLM'
  Assert-Equal (Test-FusionStaleUserComOverride -Effective $effective) $false 'no HKCU key: not stale'
  $result = Remove-FusionStaleUserComOverride -BackupDir $backupDir -Roots $roots
  Assert-Equal $result.Removed $false 'no HKCU key: nothing removed'
  Assert-Equal $result.Reason 'no per-user COM class' 'no HKCU key: reason is reported'
  Assert-Equal (Test-Path -LiteralPath $backupDir) $false 'no HKCU key: no backup directory is created'
  $status = Get-StatusText
  Assert-Match $status 'HKCU DLL: none' '-Status (no key): HKCU is none'
  Assert-Match $status ([regex]::Escape($installedDll)) '-Status (no key): effective is the machine DLL'
  Assert-True ($status -notmatch 'WARNING') '-Status (no key): no warning'

  # --- 2. per-user key equal to the machine DLL: not stale, unchanged ------
  Set-ComRegistration $roots.HkcuClasses $installedDll
  $effective = Get-FusionEffectiveDll -Roots $roots
  Assert-Equal $effective.HkcuDll $installedDll 'equal key: effective returns the HKCU value'
  Assert-Equal $effective.EffectiveDll $installedDll 'equal key: effective DLL is that value'
  Assert-Equal $effective.Source 'HKCU' 'equal key: HKCU supplies it'
  Assert-Equal (Test-FusionStaleUserComOverride -Effective $effective) $false 'equal key: not stale'
  $result = Remove-FusionStaleUserComOverride -BackupDir $backupDir -Roots $roots
  Assert-Equal $result.Removed $false 'equal key: nothing removed'
  Assert-Equal $result.Reason 'the per-user COM class points at the machine DLL' 'equal key: reason is reported'
  Assert-True (Test-Path -LiteralPath (Join-Path (Join-Path $roots.HkcuClasses 'CLSID') $identity.Clsid)) 'equal key: the key is unchanged'
  $status = Get-StatusText
  Assert-Match $status ([regex]::Escape($installedDll)) '-Status (equal): HKCU is the installed DLL'
  Assert-True ($status -notmatch 'WARNING') '-Status (equal): no warning'

  # --- 3. per-user key pointing elsewhere: backed up, then removed ---------
  Set-ComRegistration $roots.HkcuClasses $foreignDll
  $effective = Get-FusionEffectiveDll -Roots $roots
  Assert-Equal $effective.HkcuDll $foreignDll 'foreign key: effective returns the HKCU value'
  Assert-Equal $effective.EffectiveDll $foreignDll 'foreign key: effective DLL is the per-user DLL'
  Assert-Equal (Test-FusionStaleUserComOverride -Effective $effective) $true 'foreign key: stale'
  $status = Get-StatusText
  Assert-Match $status 'WARNING' '-Status (foreign): warning is printed'
  Assert-Match $status 're-run the installer as this user' '-Status (foreign): warning names the installer'
  Assert-Match $status 'reg\.exe delete' '-Status (foreign): warning names the manual delete'
  $result = Remove-FusionStaleUserComOverride -BackupDir $backupDir -Roots $roots
  Assert-Equal $result.Removed $true 'foreign key: removed'
  Assert-Equal $result.RemovedDll $foreignDll 'foreign key: removed DLL is reported'
  Assert-Equal (Split-Path -Parent $result.BackupPath) $backupDir 'foreign key: backup path is in the backup directory'
  Assert-True (Test-Path -LiteralPath $result.BackupPath) 'foreign key: the backup file exists'
  $backupText = Get-Content -LiteralPath $result.BackupPath -Raw
  Assert-Match $backupText ([regex]::Escape($identity.Clsid)) 'foreign key: the backup contains the CLSID'
  # A .reg file escapes each backslash in a REG_SZ value as two.
  Assert-Match $backupText ([regex]::Escape($foreignDll.Replace('\', '\\'))) 'foreign key: the backup contains the removed DLL'
  Assert-Equal (Test-Path -LiteralPath (Join-Path (Join-Path $roots.HkcuClasses 'CLSID') $identity.Clsid)) $false 'foreign key: the key is removed'
  Assert-Equal (Test-Path -LiteralPath (Join-Path (Join-Path $roots.HklmClasses 'CLSID') $identity.Clsid)) $true 'foreign key: the machine key is untouched'
  $status = Get-StatusText
  Assert-Match $status 'HKCU DLL: none' '-Status (after removal): HKCU is none'
  Assert-True ($status -notmatch 'WARNING') '-Status (after removal): no warning'

  # --- 4. backup failure: nothing deleted, failure reported ----------------
  Set-ComRegistration $roots.HkcuClasses $foreignDll
  $blocked = Join-Path $env:TEMP ("fusion-r57-blocked-" + [Guid]::NewGuid().ToString('N').Substring(0, 8))
  Set-Content -LiteralPath $blocked -Value 'not a directory'
  $result = Remove-FusionStaleUserComOverride -BackupDir $blocked -Roots $roots
  Assert-Equal $result.Removed $false 'backup failure: nothing removed'
  Assert-True (-not [string]::IsNullOrWhiteSpace($result.Failure)) 'backup failure: a failure is reported'
  Assert-Equal (Test-Path -LiteralPath (Join-Path (Join-Path $roots.HkcuClasses 'CLSID') $identity.Clsid)) $true 'backup failure: the key is still there'
  Assert-Equal (Test-Path -LiteralPath (Join-Path (Join-Path $roots.HklmClasses 'CLSID') $identity.Clsid)) $true 'backup failure: the machine key is untouched'
  $status = Get-StatusText
  Assert-Match $status 'WARNING' '-Status (backup failure): the stale key is still reported'
} finally {
  if (Test-Path -LiteralPath $scratch) { Remove-Item -LiteralPath $scratch -Recurse -Force -ErrorAction SilentlyContinue }
  if ($blocked -and (Test-Path -LiteralPath $blocked)) { Remove-Item -LiteralPath $blocked -Force -ErrorAction SilentlyContinue }
  if (Test-Path -LiteralPath $backupDir) { Remove-Item -LiteralPath $backupDir -Recurse -Force -ErrorAction SilentlyContinue }
}

Write-Host ''
if ($script:Failures -eq 0) {
  Write-Host 'registration-state: PASS'
  exit 0
} else {
  Write-Host ("registration-state: FAIL ({0} check(s))" -f $script:Failures) -ForegroundColor Red
  exit 1
}
