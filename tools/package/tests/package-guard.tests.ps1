# R58 A4 test: the package build-path guard.
#
# Scratch directories only; nothing outside %TEMP% is read or written. There is no
# test framework in this repository, so this follows the tooling scripts' plain
# result-object/exit-code pattern.

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
. (Join-Path $PSScriptRoot '..\package-guard.ps1')

$root = Join-Path $env:TEMP ("fusion-r58-guard-" + [Guid]::NewGuid().ToString('N').Substring(0, 8))
$planted = 'C:\Users\builder\worktmp\fusion-r58\native'
$script:Failures = 0

function Assert-True {
  param([bool]$Condition, [string]$Message)
  if ($Condition) { Write-Host "PASS  $Message" }
  else { Write-Host "FAIL  $Message" -ForegroundColor Red; $script:Failures++ }
}

try {
  # --- a clean package: nothing to find ------------------------------------
  $clean = Join-Path $root 'clean'
  New-Item -ItemType Directory -Force (Join-Path $clean 'bin') | Out-Null
  Set-Content -LiteralPath (Join-Path $clean 'bin\readme.txt') -Value 'no build paths here' -Encoding Ascii
  $result = Test-FusionPackageBuildPaths -PackageRoot $clean -ForbiddenPaths @($planted)
  Assert-True ($result.Ok) 'clean package passes'
  Assert-True ($result.Scanned -eq 1) 'clean package scanned its file'
  Assert-True ($result.Unexpected.Count -eq 0) 'clean package has no unexpected hit'

  # --- a planted ASCII path fails, and names the file ---------------------
  $dirty = Join-Path $root 'dirty'
  New-Item -ItemType Directory -Force (Join-Path $dirty 'bin') | Out-Null
  Set-Content -LiteralPath (Join-Path $dirty 'bin\host.txt') -Value ("prefix " + $planted + "/runtime-release/lib/libime") -Encoding Ascii
  $result = Test-FusionPackageBuildPaths -PackageRoot $dirty -ForbiddenPaths @($planted)
  Assert-True (-not $result.Ok) 'planted ASCII path fails the package'
  Assert-True ($result.Unexpected.Count -ge 1) 'planted ASCII path is reported'
  Assert-True (@($result.Unexpected | Where-Object { $_.File -eq 'bin/host.txt' }).Count -ge 1) 'planted ASCII path names its file'
  Assert-True (@($result.Unexpected | Where-Object { $_.Encoding -eq 'ascii/utf-8' }).Count -ge 1) 'planted ASCII path is reported as ASCII'

  # --- the same path in UTF-16LE is found too -----------------------------
  $wide = Join-Path $root 'wide'
  New-Item -ItemType Directory -Force (Join-Path $wide 'bin') | Out-Null
  Set-Content -LiteralPath (Join-Path $wide 'bin\host.bin') -Value $planted -Encoding Unicode
  $result = Test-FusionPackageBuildPaths -PackageRoot $wide -ForbiddenPaths @($planted)
  Assert-True (-not $result.Ok) 'planted UTF-16LE path fails the package'
  Assert-True (@($result.Unexpected | Where-Object { $_.Encoding -eq 'utf-16le' }).Count -ge 1) 'planted UTF-16LE path is reported as UTF-16LE'

  # --- an allowed hit is explicit, and still printed ----------------------
  $allowed = @([pscustomobject]@{
      File = 'bin/host.txt'; Path = $planted; Encoding = 'any'
      Reason = 'test: a third-party compile-time string that is never used at run time'
    })
  $result = Test-FusionPackageBuildPaths -PackageRoot $dirty -ForbiddenPaths @($planted) -AllowedHits $allowed
  Assert-True ($result.Ok) 'an explicitly allowed hit passes'
  Assert-True ($result.Allowed.Count -ge 1) 'the allowed hit is reported'
  Assert-True ($result.Unexpected.Count -eq 0) 'an allowed hit is not unexpected'
} finally {
  if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue }
}

Write-Host ''
if ($script:Failures -eq 0) {
  Write-Host 'package-guard: PASS'
  exit 0
} else {
  Write-Host ("package-guard: FAIL ({0} check(s))" -f $script:Failures) -ForegroundColor Red
  exit 1
}
