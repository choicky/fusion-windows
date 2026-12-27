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

# Inspect bytes and resources without loading code into the build process.
function Assert-FusionTipBinary {
  param([string]$Path, [ValidateSet('x86','x64')][string]$Arch, [string]$Version, [string]$Commit)
  if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { throw "Missing $Arch TIP: $Path" }
  $bytes = [IO.File]::ReadAllBytes($Path)
  $pe = [BitConverter]::ToInt32($bytes, 60)
  $machine = if ($Arch -eq 'x86') { 0x14c } else { 0x8664 }
  if ([BitConverter]::ToUInt16($bytes, 0) -ne 0x5a4d -or
      [BitConverter]::ToUInt32($bytes, $pe) -ne 0x4550 -or
      [BitConverter]::ToUInt16($bytes, $pe+4) -ne $machine -or
      !([BitConverter]::ToUInt16($bytes, $pe+22) -band 0x2000)) {
    throw "Wrong machine or DLL type for $Arch TIP"
  }
  $image = [Text.Encoding]::ASCII.GetString($bytes)
  # Import and delay-import names are NUL-terminated ASCII. Reject their
  # presence anywhere, even if an import is later resolved dynamically.
  if ($Arch -eq 'x86' -and $image -match '(?i)(?:msvcp140|vcruntime140|api-ms-win-crt-|ucrtbase)[\w.-]*\.dll\x00') {
    throw "Dynamic runtime in x86 TIP: $($Matches[0].TrimEnd([char]0))"
  }
  $info = [Diagnostics.FileVersionInfo]::GetVersionInfo($Path)
  $build = "$Version+$($Commit.Substring(0,7))"
  # The diagnostic identity is the full ASCII SHA. A matching short suffix alone is insufficient.
  if ($info.FileVersion -cne "$Version.0" -or $info.ProductVersion -cne $build -or
      $info.FileDescription -cne 'Fusion Text Service' -or !$image.Contains($Commit + [char]0)) {
    throw "Wrong version or source identity for $Arch TIP, expected $build ($Commit)"
  }
}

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
    if ($file.Name -ieq 'r53_overhead.exe') { throw 'Test-only r53_overhead.exe in package' }
    if ($file.Name -ieq 'r75_candidate_bench.exe') { throw 'Test-only r75_candidate_bench.exe in package' }
    if ($file.Name -ieq 'FusionFaultHost.exe') { throw 'Test-only FusionFaultHost.exe in package' }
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

# Return the ordered package allowance spec (file, logical root, slash form,
# count and reason). The vcpkg build can live outside the native work root. Pass
# the spec and normalized path variants to New-FusionBuildPathAllowances;
# that function rejects unknown root kinds and expands the supplied paths.
function Get-FusionPackageBuildPathAllowanceSpec {
  param([bool]$VcpkgInWorkRoot = $true)

  # The readers behind each allowed string, with the source citations.
  $reasonLogFile = 'FCITX_LOG/FCITX_ASSERT (fcitx-utils/log.h, macros.h) and kenlm UTIL_THROW (kenlm/util/exception.hh) embed __FILE__ in log and exception text; no code reads it to locate data.'
  $reasonLibimeModel = 'LIBIME_INSTALL_LIBDATADIR (libime/CMakeLists.txt); DefaultLanguageModelResolver::languageModelFileNameForLanguage (src/libime/core/languagemodel.cpp) reads it only when LIBIME_MODEL_DIRS is unset, and the Host sets that to lib/libime (src/host/package_paths.cpp).'
  $reasonLegacyPaths = 'FCITX_INSTALL_* table of the legacy StandardPath::fcitxPath (fcitx-utils/standardpath.cpp); only IconTheme and the deprecated ini parser read it, neither on the headless Host path: no UI addon is enabled and Fusion renders its own text.'
  $reasonLibimeDicts = 'LIBIME_INSTALL_PKGDATADIR fallbacks for data/libime/sc.dict and extb.dict (im/pinyin/pinyin.cpp, PinyinEngine); used only when the package data is missing, and the package ships both files.'
  $reasonPdbPath = 'CodeView (RSDS) record of a vcpkg-built runtime DLL: the PDB path of the build tree, debug metadata, never read to locate data.'
  $reasonIntl = 'gettext libintl compile-time default locale and library directories; every domain the product uses is bound with bindtextdomain (fcitx-utils/i18n.cpp), which overrides the defaults.'

  # The allowlist is derived from the roots this build actually uses. A root
  # outside the user profile contributes no profile entries, so an external
  # WorkRoot cannot make the list stale; a non-ASCII root is reported by the
  # scanner as utf-8, and this expansion selects that encoding.
  $allowSpec = New-Object System.Collections.ArrayList
  $addAllowance = {
    param([string]$File, [string]$Root, [bool]$Slash, [int]$Count, [string]$Reason)
    [void]$allowSpec.Add([pscustomobject]@{
        File = $File; Root = $Root; Slash = $Slash; Count = $Count; Reason = $Reason
      })
  }
  foreach ($pair in @(
      @('bin/IMECore.dll', 18),
      @('bin/IMEPinyin.dll', 2),
      @('bin/IMETable.dll', 2),
      @('bin/Fcitx5Core.dll', 7),
      @('bin/Fcitx5Utils.dll', 4),
      # Only fcitx5 clipboard.cpp remains after mapping the static Chinese addons.
      @('bin/FusionFcitxHost.dll', 1))) {
    foreach ($root in @('profile', 'work', 'upstream')) {
      & $addAllowance $pair[0] $root $false $pair[1] $reasonLogFile
    }
  }
  & $addAllowance 'bin/IMECore.dll' 'profile' $true 1 $reasonLibimeModel
  & $addAllowance 'bin/IMECore.dll' 'work' $true 1 $reasonLibimeModel
  & $addAllowance 'bin/Fcitx5Utils.dll' 'profile' $true 7 $reasonLegacyPaths
  & $addAllowance 'bin/Fcitx5Utils.dll' 'work' $true 7 $reasonLegacyPaths
  & $addAllowance 'bin/FusionFcitxHost.dll' 'profile' $true 2 $reasonLibimeDicts
  & $addAllowance 'bin/FusionFcitxHost.dll' 'work' $true 2 $reasonLibimeDicts
  # A cached dependency embeds its own build location. Only expect the native
  # work prefix in those same records if it is an ancestor of vcpkg.
  $dependencyRoots = if ($VcpkgInWorkRoot) { @('profile', 'work', 'vcpkg') } else { @('profile', 'vcpkg') }
  foreach ($file in @(
      'bin/boost_container-vc145-mt-x64-1_92.dll',
      'bin/boost_iostreams-vc145-mt-x64-1_92.dll',
      'bin/boost_random-vc145-mt-x64-1_92.dll',
      'bin/charset-1.dll',
      'bin/getopt.dll',
      'bin/iconv-2.dll',
      'bin/intl-8.dll',
      'bin/pkgconf-8.dll',
      'bin/pthreadVC3.dll',
      'bin/pthreadVCE3.dll',
      'bin/pthreadVSE3.dll',
      'bin/uv.dll',
      'bin/zstd.dll')) {
    foreach ($root in $dependencyRoots) {
      & $addAllowance $file $root $false 1 $reasonPdbPath
    }
  }
  foreach ($root in $dependencyRoots) {
    & $addAllowance 'bin/intl-8.dll' $root $true 2 $reasonIntl
  }
  $allowSpec.ToArray()
}

# Normalize a supplied filesystem path relative to the caller's PowerShell
# location. An omitted root stays empty; invalid paths propagate an error.
function ConvertTo-FusionPackageRoot {
  param([string]$Path)

  if (-not $Path) { return '' }
  [IO.Path]::GetFullPath($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path))
}

# Return forbidden roots and their exact allowances for one build. Supply
# absolute, normalized filesystem paths. Path and allowance errors propagate.
function Get-FusionPackageBuildPathPolicy {
  param(
    [string]$ProfileRoot,
    [string]$BuildDir,
    [string]$UpstreamRoot,
    [string]$VcpkgRoot
  )

  $profilePath = $ProfileRoot
  $profileSlash = $profilePath.Replace([char]92, [char]47)
  $workRoot = Split-Path -Parent $UpstreamRoot
  $workRootSlash = $workRoot.Replace([char]92, [char]47)
  $vcpkgSlash = $VcpkgRoot.Replace([char]92, [char]47)
  $upstreamSlash = $UpstreamRoot.Replace([char]92, [char]47)
  $forbiddenRoots = @($profilePath, $BuildDir, $VcpkgRoot, $UpstreamRoot, $workRoot)

  $paths = @{
    profile = $profilePath; profileSlash = $profileSlash
    work = $workRoot; workSlash = $workRootSlash
    upstream = $UpstreamRoot; upstreamSlash = $upstreamSlash
    vcpkg = $VcpkgRoot; vcpkgSlash = $vcpkgSlash
  }
  $profileUsed = $workRoot.StartsWith($profilePath, [StringComparison]::OrdinalIgnoreCase) -or
    $UpstreamRoot.StartsWith($profilePath, [StringComparison]::OrdinalIgnoreCase) -or
    $VcpkgRoot.StartsWith($profilePath, [StringComparison]::OrdinalIgnoreCase)
  $prefix = $workRoot.TrimEnd('\') + '\'
  $inWork = $VcpkgRoot.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)
  $spec = Get-FusionPackageBuildPathAllowanceSpec -VcpkgInWorkRoot $inWork
  $allowedHits = New-FusionBuildPathAllowances -Spec $spec -Paths $paths -IncludeProfile $profileUsed

  [pscustomobject]@{
    ForbiddenRoots = $forbiddenRoots
    AllowedHits = @($allowedHits)
  }
}
