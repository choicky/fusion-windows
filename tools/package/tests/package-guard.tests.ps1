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
$nonAscii = 'C:\Users\构建者\worktmp\native'
$script:Failures = 0

function Assert-True {
  param([bool]$Condition, [string]$Message)
  if ($Condition) { Write-Host "PASS  $Message" }
  else { Write-Host "FAIL  $Message" -ForegroundColor Red; $script:Failures++ }
}

function New-AllowedEntry {
  param([string]$File, [string]$Path, [string]$Encoding, [int]$Count)
  return [pscustomobject]@{
    File = $File; Path = $Path; Encoding = $Encoding; Count = $Count
    Reason = 'test: a compile-time string that is never used to locate data at run time'
  }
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
  Assert-True ($result.Stale.Count -eq 0) 'clean package has no stale entry'

  # --- a planted ASCII path fails, and names the file, encoding and count --
  $dirty = Join-Path $root 'dirty'
  New-Item -ItemType Directory -Force (Join-Path $dirty 'bin') | Out-Null
  Set-Content -LiteralPath (Join-Path $dirty 'bin\host.txt') -Value ("prefix " + $planted + "/runtime-release/lib/libime") -Encoding Ascii
  $result = Test-FusionPackageBuildPaths -PackageRoot $dirty -ForbiddenPaths @($planted)
  Assert-True (-not $result.Ok) 'planted ASCII path fails the package'
  $hit = @($result.Unexpected | Where-Object { $_.File -eq 'bin/host.txt' -and $_.Encoding -eq 'ascii/utf-8' })
  Assert-True ($hit.Count -eq 1) 'planted ASCII path is reported as ASCII'
  Assert-True ($hit.Count -eq 1 -and $hit[0].Count -eq 1) 'planted ASCII path reports one occurrence'

  # --- the same path twice is one hit with count two ----------------------
  $twice = Join-Path $root 'twice'
  New-Item -ItemType Directory -Force (Join-Path $twice 'bin') | Out-Null
  Set-Content -LiteralPath (Join-Path $twice 'bin\host.txt') -Value ("$planted $planted") -Encoding Ascii
  $result = Test-FusionPackageBuildPaths -PackageRoot $twice -ForbiddenPaths @($planted)
  $hit = @($result.Unexpected | Where-Object { $_.Encoding -eq 'ascii/utf-8' })
  Assert-True ($hit.Count -eq 1 -and $hit[0].Count -eq 2) 'two occurrences are one hit with count two'

  # --- the same path in UTF-16LE is found too -----------------------------
  $wide = Join-Path $root 'wide'
  New-Item -ItemType Directory -Force (Join-Path $wide 'bin') | Out-Null
  Set-Content -LiteralPath (Join-Path $wide 'bin\host.bin') -Value $planted -Encoding Unicode
  $result = Test-FusionPackageBuildPaths -PackageRoot $wide -ForbiddenPaths @($planted)
  $hit = @($result.Unexpected | Where-Object { $_.Encoding -eq 'utf-16le' })
  Assert-True ($hit.Count -eq 1 -and $hit[0].Count -eq 1) 'planted UTF-16LE path is reported as UTF-16LE'

  # --- a non-ASCII build root: UTF-8 bytes and UTF-16LE -------------------
  $utf8dir = Join-Path $root 'utf8'
  New-Item -ItemType Directory -Force (Join-Path $utf8dir 'bin') | Out-Null
  Set-Content -LiteralPath (Join-Path $utf8dir 'bin\host.txt') -Value ("prefix " + $nonAscii) -Encoding UTF8
  $result = Test-FusionPackageBuildPaths -PackageRoot $utf8dir -ForbiddenPaths @($nonAscii)
  $hit = @($result.Unexpected | Where-Object { $_.Encoding -eq 'utf-8' })
  Assert-True ($hit.Count -eq 1 -and $hit[0].Count -eq 1) 'a non-ASCII root planted as UTF-8 is found as UTF-8'
  Assert-True (@($result.Unexpected | Where-Object { $_.Encoding -eq 'ascii/utf-8' }).Count -eq 0) 'the non-ASCII root is not reported as a byte match'

  $wideNonAscii = Join-Path $root 'wide-non-ascii'
  New-Item -ItemType Directory -Force (Join-Path $wideNonAscii 'bin') | Out-Null
  Set-Content -LiteralPath (Join-Path $wideNonAscii 'bin\host.bin') -Value $nonAscii -Encoding Unicode
  $result = Test-FusionPackageBuildPaths -PackageRoot $wideNonAscii -ForbiddenPaths @($nonAscii)
  $hit = @($result.Unexpected | Where-Object { $_.Encoding -eq 'utf-16le' })
  Assert-True ($hit.Count -eq 1 -and $hit[0].Count -eq 1) 'a non-ASCII root planted as UTF-16LE is found as UTF-16LE'

  # --- an exact allowed hit passes; a wider one does not ------------------
  $allowed = @(New-AllowedEntry -File 'bin/host.txt' -Path $planted -Encoding 'ascii/utf-8' -Count 1)
  $result = Test-FusionPackageBuildPaths -PackageRoot $dirty -ForbiddenPaths @($planted) -AllowedHits $allowed
  Assert-True ($result.Ok) 'an exact allowed hit passes'
  Assert-True ($result.Allowed.Count -eq 1 -and $result.Allowed[0].Count -eq 1) 'the allowed hit is reported with its count'
  Assert-True ($result.Unexpected.Count -eq 0) 'an allowed hit is not unexpected'
  Assert-True ($result.Stale.Count -eq 0) 'a used entry is not stale'

  $overCount = @(New-AllowedEntry -File 'bin/host.txt' -Path $planted -Encoding 'ascii/utf-8' -Count 2)
  $result = Test-FusionPackageBuildPaths -PackageRoot $dirty -ForbiddenPaths @($planted) -AllowedHits $overCount
  Assert-True (-not $result.Ok) 'an allowed entry with the wrong count fails'
  Assert-True ($result.Unexpected.Count -eq 1 -and $result.Stale.Count -eq 1) 'the wrong count is unexpected and the entry is stale'

  $wrongEncoding = @(New-AllowedEntry -File 'bin/host.txt' -Path $planted -Encoding 'utf-16le' -Count 1)
  $result = Test-FusionPackageBuildPaths -PackageRoot $dirty -ForbiddenPaths @($planted) -AllowedHits $wrongEncoding
  Assert-True (-not $result.Ok) 'an allowed entry for another encoding fails'

  $stale = @(New-AllowedEntry -File 'bin/readme.txt' -Path $planted -Encoding 'ascii/utf-8' -Count 1)
  $result = Test-FusionPackageBuildPaths -PackageRoot $clean -ForbiddenPaths @($planted) -AllowedHits $stale
  Assert-True (-not $result.Ok -and $result.Stale.Count -eq 1) 'an unused entry is stale and fails the scan'

  # --- C2: allowances derive from the roots this build actually uses ------
  $spec = @(
    [pscustomobject]@{ File = 'bin/host.txt'; Root = 'profile'; Slash = $false; Count = 1; Reason = 'test profile row' }
    [pscustomobject]@{ File = 'bin/host.txt'; Root = 'work'; Slash = $false; Count = 1; Reason = 'test work row' }
  )
  $outsideProfile = @{
    profile = 'C:\Users\builder'; profileSlash = 'C:/Users/builder'
    work = 'D:\fusion-native'; workSlash = 'D:/fusion-native'
  }
  $entries = @(New-FusionBuildPathAllowances -Spec $spec -Paths $outsideProfile -IncludeProfile $false)
  Assert-True ($entries.Count -eq 1 -and $entries[0].Path -eq 'D:\fusion-native') 'a WorkRoot outside the profile contributes no profile entry'
  $entries = @(New-FusionBuildPathAllowances -Spec $spec -Paths $outsideProfile -IncludeProfile $true)
  Assert-True ($entries.Count -eq 2) 'the profile entry is kept when the profile is in use'

  # Exercise the same normalization and policy functions as the packager.
  $canonical = Get-FusionPackageBuildPathPolicy -ProfileRoot 'C:\Users\builder' `
    -BuildDir (ConvertTo-FusionPackageRoot 'C:\Users\builder\task\release') `
    -UpstreamRoot (ConvertTo-FusionPackageRoot 'C:\Users\builder\task\native\upstream') `
    -VcpkgRoot (ConvertTo-FusionPackageRoot 'C:\Users\builder\task\native\deps\vcpkg')
  $mixed = Get-FusionPackageBuildPathPolicy -ProfileRoot 'C:\Users\builder' `
    -BuildDir (ConvertTo-FusionPackageRoot 'C:/Users\builder/task\release') `
    -UpstreamRoot (ConvertTo-FusionPackageRoot 'C:\Users/builder\task/native\upstream') `
    -VcpkgRoot (ConvertTo-FusionPackageRoot 'C:/Users\builder/task\native/deps\vcpkg')
  Assert-True ($canonical.ForbiddenRoots.Count -eq 5 -and $canonical.AllowedHits.Count -gt 0) 'the package policy produces roots and allowances'
  Assert-True (($canonical.ForbiddenRoots -join '|') -ceq ($mixed.ForbiddenRoots -join '|')) 'mixed separators produce identical forbidden roots'
  Assert-True (($canonical.AllowedHits | ConvertTo-Json) -ceq ($mixed.AllowedHits | ConvertTo-Json)) 'mixed separators produce identical allowances'

  # A sibling with a common path prefix is not inside the native work root.
  $external = Get-FusionPackageBuildPathPolicy -ProfileRoot 'C:\Users\builder' `
    -BuildDir 'C:\Users\builder\task\release' -UpstreamRoot 'C:\Users\builder\task\native\upstream' `
    -VcpkgRoot 'C:\Users\builder\task\native-cache\deps\vcpkg'
  Assert-True ($canonical.AllowedHits.Count -eq 66 -and $external.AllowedHits.Count -eq 52) 'only the 14 dependency work-prefix allowances drop'
  Assert-True ($external.ForbiddenRoots.Count -eq 5 -and $external.ForbiddenRoots -contains 'C:\Users\builder\task\native' -and
    $external.ForbiddenRoots -contains 'C:\Users\builder\task\native-cache\deps\vcpkg') 'both independent roots remain forbidden'
  $intl = @($external.AllowedHits | Where-Object { $_.File -eq 'bin/intl-8.dll' })
  Assert-True ($intl.Count -eq 4 -and @($intl | Where-Object { $_.Path -eq 'C:/Users/builder/task/native-cache/deps/vcpkg' -and $_.Count -eq 2 }).Count -eq 1) 'external gettext paths still have exact allowances'

  # --- C2: an allowed non-ASCII root selects the utf-8 encoding -----------
  $nonAsciiStage = Join-Path $root 'non-ascii-allowed'
  New-Item -ItemType Directory -Force (Join-Path $nonAsciiStage 'bin') | Out-Null
  Set-Content -LiteralPath (Join-Path $nonAsciiStage 'bin\host.txt') -Value ("prefix " + $nonAscii) -Encoding UTF8
  $nonAsciiPaths = @{ work = $nonAscii; workSlash = ($nonAscii.Replace([char]92, [char]47)) }
  $nonAsciiSpec = @(
    [pscustomobject]@{ File = 'bin/host.txt'; Root = 'work'; Slash = $false; Count = 1; Reason = 'test non-ASCII row' }
  )
  $nonAsciiEntries = @(New-FusionBuildPathAllowances -Spec $nonAsciiSpec -Paths $nonAsciiPaths -IncludeProfile $false)
  Assert-True ($nonAsciiEntries.Count -eq 1 -and $nonAsciiEntries[0].Encoding -eq 'utf-8') 'a non-ASCII root selects the utf-8 encoding'
  $result = Test-FusionPackageBuildPaths -PackageRoot $nonAsciiStage -ForbiddenPaths @($nonAscii) -AllowedHits $nonAsciiEntries
  Assert-True ($result.Ok -and $result.Unexpected.Count -eq 0) 'an allowed non-ASCII hit passes with its derived entry'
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
