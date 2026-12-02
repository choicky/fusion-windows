# R58 A4: the package must not ship a path from the machine that built it.
#
# The package is relocatable: FusionHost resolves Fcitx data and the language model
# from its own location (src/host/package_paths.*). This guard scans every staged
# file, binary and text alike, for the builder's WorkRoot, vcpkg root, upstream
# source root, build directory and user profile path, in both the backslash and
# forward-slash spellings and in ASCII/UTF-8 and UTF-16LE. A hit fails the package
# unless it is listed in -AllowedHits with a File, Path and Reason. An allowed hit
# is printed; it is never silently accepted.
#
# The scanner reads each file once as Latin-1 (a 1:1 byte-to-char map, so ASCII
# paths match) and once as UTF-16LE (so a wide string in a binary matches too).
# Large runtime DLLs are read one at a time; peak memory is the largest file plus
# its two decoded strings.

Set-StrictMode -Version 2.0

function Get-FusionBuildPathVariants {
  param([string[]]$Paths)
  $variants = @()
  foreach ($path in @($Paths)) {
    if ([string]::IsNullOrWhiteSpace($path)) { continue }
    $trimmed = $path.TrimEnd('\', '/')
    if ($trimmed.Length -lt 8) { continue }
    $variants += $trimmed
    $variants += ($trimmed -replace '\\', '/')
  }
  return @($variants | Sort-Object -Unique)
}

function Test-FusionPackageBuildPaths {
  param(
    [Parameter(Mandatory = $true)][string]$PackageRoot,
    [Parameter(Mandatory = $true)][string[]]$ForbiddenPaths,
    [object[]]$AllowedHits = @()
  )
  $root = (Resolve-Path -LiteralPath $PackageRoot).Path.TrimEnd('\')
  $patterns = @(Get-FusionBuildPathVariants -Paths $ForbiddenPaths)
  $latin1 = [System.Text.Encoding]::GetEncoding(28591)
  $unicode = [System.Text.Encoding]::Unicode
  $files = @(Get-ChildItem -LiteralPath $root -Recurse -File | Sort-Object FullName)
  $hits = @()
  foreach ($file in $files) {
    $relative = $file.FullName.Substring($root.Length).TrimStart('\') -replace '\\', '/'
    $bytes = [System.IO.File]::ReadAllBytes($file.FullName)
    $asciiText = $latin1.GetString($bytes)
    $wideText = $unicode.GetString($bytes)
    foreach ($pattern in $patterns) {
      if ($asciiText.IndexOf($pattern, [StringComparison]::OrdinalIgnoreCase) -ge 0) {
        $hits += [pscustomobject]@{ File = $relative; Path = $pattern; Encoding = 'ascii/utf-8' }
      }
      if ($wideText.IndexOf($pattern, [StringComparison]::OrdinalIgnoreCase) -ge 0) {
        $hits += [pscustomobject]@{ File = $relative; Path = $pattern; Encoding = 'utf-16le' }
      }
    }
  }
  # A file can hold both spellings or both encodings; report one hit per file/path.
  $unique = @($hits | Sort-Object File, Path, Encoding -Unique)

  $allowed = @()
  $unexpected = @()
  foreach ($hit in $unique) {
    $match = @($AllowedHits | Where-Object {
        $_.File -eq $hit.File -and $_.Path -eq $hit.Path -and
        ($_.Encoding -eq 'any' -or $_.Encoding -eq $hit.Encoding)
      })
    if ($match.Count -gt 0) {
      $reason = $match[0].Reason
      $allowed += [pscustomobject]@{
        File = $hit.File; Path = $hit.Path; Encoding = $hit.Encoding; Reason = $reason
      }
    } else {
      $unexpected += $hit
    }
  }
  return [pscustomobject]@{
    Ok         = ($unexpected.Count -eq 0)
    Scanned    = $files.Count
    Hits       = $unique
    Allowed    = $allowed
    Unexpected = $unexpected
  }
}
