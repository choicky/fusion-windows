# R58 A4: the package must not ship a path from the machine that built it.
#
# The package is relocatable: FusionHost resolves Fcitx data, the language model
# and the translation catalogs from its own location. This guard scans every
# staged file, binary and text alike, for the builder's WorkRoot, vcpkg root,
# upstream source root, build directory and user profile path, in both the
# backslash and forward-slash spellings:
#   - as bytes through a Latin-1 decode (ASCII and any 8-bit spelling),
#   - as UTF-16LE code units (a wide string in a binary),
#   - as UTF-8 text (a non-ASCII build root, e.g. C:\Users\构建者\...).
# Every occurrence is counted. A hit passes only when -AllowedHits contains an
# entry with the same file, exact string, encoding and count, and a reason; any
# other occurrence is unexpected, and an allowlist entry with no matching hit is
# reported as stale. Allowed and unexpected hits are printed.
#
# The scanner reads each file once as bytes and decodes it only as needed; peak
# memory is the largest file plus its decoded strings.

Set-StrictMode -Version 2.0

# Returns each distinct spelling of the given paths: the path as given and with
# forward slashes, trimmed of trailing separators, in no particular order.
function Get-FusionBuildPathVariants {
  param([string[]]$Paths)
  $variants = @()
  foreach ($path in @($Paths)) {
    if ([string]::IsNullOrWhiteSpace($path)) { continue }
    $trimmed = $path.TrimEnd('\', '/')
    if ($trimmed.Length -lt 8) { continue }
    $variants += $trimmed
    $variants += ($trimmed.Replace([char]92, [char]47))
  }
  return @($variants | Sort-Object -Unique)
}

# Script-private: number of (overlapping) case-insensitive occurrences of a
# string in a decoded text.
function Get-FusionOccurrenceCount {
  param([string]$Text, [string]$Pattern)
  if ($Text.Length -eq 0 -or $Pattern.Length -eq 0) { return 0 }
  $count = 0
  $index = 0
  while ($index -le $Text.Length - $Pattern.Length) {
    $found = $Text.IndexOf($Pattern, $index, [StringComparison]::OrdinalIgnoreCase)
    if ($found -lt 0) { break }
    $count++
    $index = $found + 1
  }
  return $count
}

# Scans a staged package for the forbidden build-machine paths.
#
# Inputs:  PackageRoot   the staged package directory (required, must exist);
#          ForbiddenPaths exact path strings to search for (required);
#          AllowedHits  entries with File, Path, Encoding, Count and Reason,
#                       where File is the package-relative forward-slash path,
#                       Path is one of ForbiddenPaths (or its forward-slash
#                       spelling) and Encoding is 'ascii/utf-8', 'utf-16le' or
#                       'utf-8'.
# Output:  an object with Ok, Scanned, Hits, Allowed, Unexpected and Stale.
# Failure: throws when PackageRoot is missing or an allowed entry lacks one of
#          its five fields; otherwise every problem is reported in the result
#          (Ok is false when any hit is unexpected or any entry is stale). It
#          never writes to the package.
function Test-FusionPackageBuildPaths {
  param(
    [Parameter(Mandatory = $true)][string]$PackageRoot,
    [Parameter(Mandatory = $true)][string[]]$ForbiddenPaths,
    [object[]]$AllowedHits = @()
  )
  if (-not (Test-Path -LiteralPath $PackageRoot -PathType Container)) {
    throw "PackageRoot does not exist: $PackageRoot"
  }
  foreach ($entry in @($AllowedHits)) {
    foreach ($field in @('File', 'Path', 'Encoding', 'Count', 'Reason')) {
      if (-not $entry.PSObject.Properties[$field]) {
        throw "Allowed entry is missing $field"
      }
    }
    if ($entry.Encoding -notin @('ascii/utf-8', 'utf-16le', 'utf-8')) {
      throw "Allowed entry has an unknown Encoding: $($entry.Encoding)"
    }
  }

  $root = (Resolve-Path -LiteralPath $PackageRoot).Path.TrimEnd('\')
  $patterns = @(Get-FusionBuildPathVariants -Paths $ForbiddenPaths)
  $latin1 = [System.Text.Encoding]::GetEncoding(28591)
  $unicode = [System.Text.Encoding]::Unicode
  $utf8 = New-Object System.Text.UTF8Encoding($false, $false)
  $files = @(Get-ChildItem -LiteralPath $root -Recurse -File | Sort-Object FullName)
  $hits = @()
  foreach ($file in $files) {
    $relative = $file.FullName.Substring($root.Length).TrimStart('\').Replace([char]92, [char]47)
    $bytes = [System.IO.File]::ReadAllBytes($file.FullName)
    $asciiText = $latin1.GetString($bytes)
    $wideText = $unicode.GetString($bytes)
    $utf8Text = $null
    foreach ($pattern in $patterns) {
      $asciiCount = Get-FusionOccurrenceCount -Text $asciiText -Pattern $pattern
      if ($asciiCount -gt 0) {
        $hits += [pscustomobject]@{ File = $relative; Path = $pattern; Encoding = 'ascii/utf-8'; Count = $asciiCount }
      }
      $wideCount = Get-FusionOccurrenceCount -Text $wideText -Pattern $pattern
      if ($wideCount -gt 0) {
        $hits += [pscustomobject]@{ File = $relative; Path = $pattern; Encoding = 'utf-16le'; Count = $wideCount }
      }
      # ASCII patterns are already covered byte-for-byte by the Latin-1 pass;
      # only a pattern that needs more than one UTF-8 byte is decoded as UTF-8.
      if ($pattern -match '[^\x00-\x7F]') {
        if ($null -eq $utf8Text) { $utf8Text = $utf8.GetString($bytes) }
        $utf8Count = Get-FusionOccurrenceCount -Text $utf8Text -Pattern $pattern
        if ($utf8Count -gt 0) {
          $hits += [pscustomobject]@{ File = $relative; Path = $pattern; Encoding = 'utf-8'; Count = $utf8Count }
        }
      }
    }
  }
  $unique = @($hits | Sort-Object File, Path, Encoding -Unique)

  $allowed = @()
  $unexpected = @()
  for ($index = 0; $index -lt $unique.Count; $index++) {
    $hit = $unique[$index]
    $match = @($AllowedHits | Where-Object {
        $_.File -eq $hit.File -and $_.Path -eq $hit.Path -and
        $_.Encoding -eq $hit.Encoding -and [int]$_.Count -eq $hit.Count
      })
    if ($match.Count -gt 0) {
      $allowed += [pscustomobject]@{
        File = $hit.File; Path = $hit.Path; Encoding = $hit.Encoding; Count = $hit.Count
        Reason = $match[0].Reason
      }
    } else {
      $unexpected += $hit
    }
  }
  $stale = @()
  foreach ($entry in @($AllowedHits)) {
    $used = @($unique | Where-Object {
        $_.File -eq $entry.File -and $_.Path -eq $entry.Path -and
        $_.Encoding -eq $entry.Encoding -and $_.Count -eq [int]$entry.Count
      })
    if ($used.Count -eq 0) {
      $stale += [pscustomobject]@{ File = $entry.File; Path = $entry.Path; Encoding = $entry.Encoding; Count = [int]$entry.Count }
    }
  }
  return [pscustomobject]@{
    Ok         = ($unexpected.Count -eq 0 -and $stale.Count -eq 0)
    Scanned    = $files.Count
    Hits       = $unique
    Allowed    = $allowed
    Unexpected = $unexpected
    Stale      = $stale
  }
}

# Expands an allowlist specification into exact entries for the roots that
# this build actually uses.
#
# Inputs:  Spec    rows with File, Root ('profile'|'work'|'upstream'|'vcpkg'),
#                  Slash (forward-slash spelling), Count and Reason;
#          Paths   hashtable with each root under its key and its Slash key
#                  (for example 'work' and 'workSlash');
#          IncludeProfile  false when the build root is outside the user
#                  profile, so no occurrence of the profile string is
#                  expected (or allowed).
# Output:  the exact allowlist entries, with Encoding 'utf-8' for a root that
#          is not ASCII and 'ascii/utf-8' otherwise. Rows whose root path is
#          empty are skipped.
# Failure: throws when a row names an unknown root kind.
function New-FusionBuildPathAllowances {
  param(
    [Parameter(Mandatory = $true)][object[]]$Spec,
    [Parameter(Mandatory = $true)][hashtable]$Paths,
    [bool]$IncludeProfile = $true
  )
  $entries = @()
  foreach ($row in @($Spec)) {
    if ($row.Root -notin @('profile', 'work', 'upstream', 'vcpkg')) {
      throw "Unknown allowance root kind: $($row.Root)"
    }
    if ($row.Root -eq 'profile' -and -not $IncludeProfile) {
      continue
    }
    $key = if ($row.Slash) { $row.Root + 'Slash' } else { $row.Root }
    $path = $Paths[$key]
    if ([string]::IsNullOrWhiteSpace($path)) {
      continue
    }
    $encoding = if ($path -match '[^\x00-\x7F]') { 'utf-8' } else { 'ascii/utf-8' }
    $entries += [pscustomobject]@{
      File = $row.File; Path = $path; Encoding = $encoding
      Count = [int]$row.Count; Reason = $row.Reason
    }
  }
  return $entries
}
