# Stage 6 WP4 A4: assemble an owner-only test package from a fresh Release build.
#
# The package is a zip whose root maps directly onto the installed version
# directory (C:\Program Files\Fcitx5 Fusion\<version>\):
#
#   bin\        FusionHost.exe, FusionTray.exe, FusionTsf.dll, FusionFcitxHost.dll and every
#               runtime DLL the Host loads (all beside the executable, so no PATH
#               change is needed and Fcitx resolves its data from ..\data)
#   bin32\      FusionTsf.dll (x86 client with its runtime linked in)
#   data\       fcitx5\ (addon/input-method definitions, pinyin data) + libime\
#   lib\libime\ zh_CN.lm
#   tools\      register.ps1 / unregister.ps1 / check-state.ps1 (reused as-is)
#   install.ps1, uninstall.ps1, restart-host.ps1 and its host-state.ps1 and
#   host-recovery.ps1 helpers, host-diagnostics.ps1
#   package.json  manifest: version, source commit, runtime identity and the
#                 SHA-256 of every file
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File build-package.ps1 `
#     -BuildDir <release-build-dir> -X86Tip <x86-client-dir>\bin\FusionTsf.dll

param(
  [Parameter(Mandatory = $true)][string]$BuildDir,
  [Parameter(Mandatory = $true)][string]$X86Tip,
  [string]$RuntimeIdentity = 'runtime-wp3-20261018',
  [string]$UpstreamRoot = '',
  # The published WinUI settings client (dotnet publish output). It ships in its own
  # folder because it carries the .NET and Windows App SDK runtimes, which must not be
  # merged into bin\ beside the Host's DLLs.
  [string]$SettingsAppDir = '',
  [string]$VcpkgRoot = '',
  [string]$OutDir = '',
  [string]$RepoRoot = ''
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
. (Join-Path $PSScriptRoot 'package-guard.ps1')

if (-not $RepoRoot) { $RepoRoot = Join-Path $PSScriptRoot '..\..' }
$RepoRoot = ConvertTo-FusionPackageRoot $RepoRoot
$productVersion = (Get-Content -LiteralPath (Join-Path $RepoRoot 'VERSION') -Raw).Trim()
if ($productVersion -cnotmatch '^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$') {
  throw "VERSION must contain a numeric major.minor.patch version: $productVersion"
}
$BuildDir = ConvertTo-FusionPackageRoot $BuildDir
$SettingsAppDir = ConvertTo-FusionPackageRoot $SettingsAppDir
$VcpkgRoot = ConvertTo-FusionPackageRoot $VcpkgRoot
$UpstreamRoot = ConvertTo-FusionPackageRoot $UpstreamRoot
if (-not $OutDir) { $OutDir = Join-Path $RepoRoot 'build-packages' }
$OutDir = ConvertTo-FusionPackageRoot $OutDir
if (-not $VcpkgRoot) { throw 'Pass the pinned vcpkg root as -VcpkgRoot for the package path guard' }
New-Item -ItemType Directory -Force $OutDir | Out-Null

$binDir = Join-Path $BuildDir 'bin'
$dataDir = Join-Path $BuildDir 'data'
$libDir = Join-Path $BuildDir 'lib'
foreach ($required in @(
    (Join-Path $binDir 'FusionHost.exe'),
    (Join-Path $binDir 'FusionTray.exe'),
    (Join-Path $binDir 'FusionTsf.dll'),
    (Join-Path $binDir 'FusionFcitxHost.dll'),
    (Join-Path $binDir 'opencc.dll'),
    (Join-Path $binDir 'Fcitx5Core.dll'),
    (Join-Path $binDir 'Fcitx5Utils.dll'),
    (Join-Path $dataDir 'fcitx5\addon\pinyin.conf'),
    (Join-Path $dataDir 'fcitx5\inputmethod\pinyin.conf'),
    (Join-Path $dataDir 'fcitx5\inputmethod\shuangpin.conf'),
    (Join-Path $dataDir 'libime\sc.dict'),
    (Join-Path $libDir 'libime\zh_CN.lm'))) {
  if (-not (Test-Path -LiteralPath $required)) {
    throw "Release build is incomplete, missing: $required"
  }
}

$temporaryRoot = Join-Path $OutDir ('.stage-fusion-' + [Guid]::NewGuid().ToString('N'))
$stage = Join-Path $temporaryRoot 'package'
New-Item -ItemType Directory -Force $stage | Out-Null
try {
  New-Item -ItemType Directory -Force (Join-Path $stage 'bin') | Out-Null
  New-Item -ItemType Directory -Force (Join-Path $stage 'tools') | Out-Null

  New-Item -ItemType Directory (Join-Path $stage 'bin32') | Out-Null
  Copy-Item -LiteralPath $X86Tip -Destination (Join-Path $stage 'bin32\FusionTsf.dll')

  # bin: the Host, the SCEL converter, the TSF DLL, the Host's own module and every runtime DLL. The
  # post-build step already staged the runtime beside the binaries, so this is
  # exactly the set the Host resolves without any PATH change (A3). Test
  # executables and the development activation helper are not product files and
  # are deliberately left out.
  foreach ($file in Get-ChildItem -LiteralPath $binDir -File -Filter '*.dll') {
    Copy-Item -LiteralPath $file.FullName -Destination (Join-Path $stage 'bin') -Force
  }
  foreach ($name in @('FusionHost.exe', 'FusionTray.exe', 'scel2org5.exe')) {
    Copy-Item -LiteralPath (Join-Path $binDir $name) -Destination (Join-Path $stage 'bin') -Force
  }
  foreach ($name in @('FusionHost.exe', 'FusionTray.exe', 'scel2org5.exe', 'FusionTsf.dll', 'FusionFcitxHost.dll')) {
    if (-not (Test-Path -LiteralPath (Join-Path $stage "bin\$name"))) {
      throw "Release build did not produce bin\$name"
    }
  }
  # bin\settings provides the WinUI entry point for the tray and Start Menu.
  if (-not $SettingsAppDir) {
    throw 'SettingsAppDir is required: pass the published WinUI settings client folder'
  }
  foreach ($requiredAppFile in @('FusionSettings.exe', 'FusionSettings.dll', 'hostfxr.dll')) {
    if (-not (Test-Path -LiteralPath (Join-Path $SettingsAppDir $requiredAppFile))) {
      throw "the published settings client is missing $requiredAppFile ($SettingsAppDir)"
    }
  }
  . (Join-Path $PSScriptRoot 'runtime-notices.ps1')
  $noticeInventory = Join-Path $RepoRoot 'third_party/runtime-distribution/licenses/publish/RESOLVED-PACKAGES.txt'
  Assert-FusionRuntimeNotices $SettingsAppDir $noticeInventory
  Copy-Item -LiteralPath $SettingsAppDir -Destination (Join-Path $stage 'bin\settings') -Recurse -Force
  Remove-Item -LiteralPath (Join-Path $stage 'bin/settings/fusion-publish.assets.json')
  # Portable PDBs are debug artifacts and carry the builder's source paths; they are
  # not product files. Drop them so the shipped folder is relocatable.
  Get-ChildItem -LiteralPath (Join-Path $stage 'bin\settings') -Recurse -File -Filter '*.pdb' -ErrorAction SilentlyContinue |
    Remove-Item -Force

  # The client's startup trace is a run artifact, not a product file: when the app is
  # launched from the publish folder with no usable local-app-data folder, it writes
  # `fusion-settings\trace.log` beside itself, and the whole folder is copied here. Drop
  # that one known path so a package built after a local run does not ship a log.
  $strayTrace = Join-Path $stage 'bin\settings\fusion-settings\trace.log'
  if (Test-Path -LiteralPath $strayTrace) {
    Remove-Item -LiteralPath $strayTrace -Force
    Write-Host 'Excluded the settings client run log from the published folder: fusion-settings\trace.log'
  }

  # data/ and lib/libime: the Fcitx data root the runtime resolves from ..\data.
  Copy-Item -LiteralPath $dataDir -Destination (Join-Path $stage 'data') -Recurse -Force
  New-Item -ItemType Directory -Force (Join-Path $stage 'lib') | Out-Null
  Copy-Item -LiteralPath (Join-Path $libDir 'libime') -Destination (Join-Path $stage 'lib\libime') -Recurse -Force
  $runtime = [ordered]@{
    identity = $RuntimeIdentity
    machine = $env:COMPUTERNAME
    rebuilt = 'rebuilt from the pinned sources by tools/fcitx/build-native.ps1 for this owner-test package'
    patches = @('fcitx5-msvc.patch', 'chinese-addons-msvc.patch')
  }
  if ($UpstreamRoot) {
    New-Item -ItemType Directory -Force (Join-Path $stage 'licenses\runtime') | Out-Null
    foreach ($pair in @(@('fcitx5','fcitx5'),@('fcitx5-chinese-addons','fcitx5-chinese-addons'),@('libime','libime'))) {
      $source = Join-Path $UpstreamRoot "$($pair[0])"
      if (-not (Test-Path -LiteralPath (Join-Path $source '.git'))) { throw "Pinned runtime source is missing: $source" }
      $licensePath = Join-Path $source 'LICENSES\LGPL-2.1-or-later.txt'
      if (-not (Test-Path -LiteralPath $licensePath)) { throw "Required LGPL license text is missing: $licensePath" }
      Copy-Item -LiteralPath $licensePath -Destination (Join-Path $stage "licenses\runtime\$($pair[1])-LGPL-2.1-or-later.txt") -Force
      $archive = Join-Path $stage "source\runtime\$($pair[1])-source.zip"
      $archiveParent = Split-Path -Parent $archive
      New-Item -ItemType Directory -Force $archiveParent | Out-Null
      $sourceCommit = (& git -C $source rev-parse HEAD).Trim()
      if ($LASTEXITCODE -ne 0) { throw "Cannot identify pinned source HEAD: $source" }
      $oldPreference = $ErrorActionPreference
      $ErrorActionPreference = 'Continue'
      try { & git -C $source archive --format=zip --output=$archive $sourceCommit }
      finally { $ErrorActionPreference = $oldPreference }
      if ($LASTEXITCODE -ne 0) { throw "Could not create corresponding-source archive for $source" }
      $runtime[$pair[1]] = $sourceCommit
    }
    # The enhanced Chinese addon redistributes two data sources of its own, and this package
    # carries both of them: the MoQi reverse-lookup table (MIT, fetched at build time by
    # pinned hash) and the production English lexicon (its own notice and integrity
    # manifest). Their notices travel with the runtime licence texts.
    $chineseSource = Join-Path $UpstreamRoot 'fcitx5-chinese-addons'
    foreach ($notice in @(@('third_party\moqima-tables.LICENSE', 'moqima-tables.LICENSE'),
                          @('data-licenses\english\NOTICE', 'english-lexicon.NOTICE'),
                          @('data-licenses\english\manifest.json', 'english-lexicon.manifest.json'))) {
      $from = Join-Path $chineseSource $notice[0]
      if (-not (Test-Path -LiteralPath $from)) { throw "Required data notice is missing: $from" }
      Copy-Item -LiteralPath $from -Destination (Join-Path $stage "licenses\runtime\$($notice[1])") -Force
    }
    $runtime.sourceArchives = 'source/runtime/*-source.zip (pinned source)'
    $runtime.sourceAccess = 'licenses/runtime-distribution/SOURCE-ACCESS.txt'
    $runtime.buildInstructions = $runtime.sourceAccess
  }

  # These vcpkg ports provide the native dependency DLLs staged beside the Host.
  $vcpkgNotices = Join-Path $stage 'licenses\runtime\vcpkg'
  New-Item -ItemType Directory -Force $vcpkgNotices | Out-Null
  Copy-Item (Join-Path $BuildDir 'opencc-notices\*.txt') $vcpkgNotices -Force
  foreach ($port in @('boost-container', 'boost-iostreams', 'boost-random', 'libiconv',
      'getopt-win32', 'gettext-libintl', 'pkgconf', 'pthreads', 'libuv', 'zstd')) {
    $copyright = Join-Path $VcpkgRoot "installed\x64-windows\share\$port\copyright"
    if (-not (Test-Path -LiteralPath $copyright -PathType Leaf)) {
      throw "Required vcpkg copyright notice is missing: $copyright"
    }
    Copy-Item -LiteralPath $copyright -Destination (Join-Path $vcpkgNotices "$port.txt")
  }

  # The native build supplies the catalog through the product's data tree.
  if (-not (Test-Path -LiteralPath (Join-Path $stage 'data\locale\zh_CN\LC_MESSAGES\fcitx5-chinese-addons.mo'))) {
    throw 'Release build is missing the pinned addons zh_CN catalog. Rebuild the native runtime.'
  }

  # Ship the runtime source-access instructions and license notices.
  $noticeRoot = Join-Path $RepoRoot 'third_party\runtime-distribution'
  if (-not (Test-Path -LiteralPath (Join-Path $noticeRoot 'SOURCE-ACCESS.txt'))) {
    throw "Runtime source-access and license notices are missing: $noticeRoot"
  }
  Copy-Item -LiteralPath $noticeRoot -Destination (Join-Path $stage 'licenses\runtime-distribution') -Recurse -Force

  # Reuse the existing registration scripts instead of duplicating their logic.
  foreach ($script in @('register.ps1', 'unregister.ps1', 'check-state.ps1')) {
    Copy-Item -LiteralPath (Join-Path $RepoRoot "tools\tsf\$script") -Destination (Join-Path $stage 'tools') -Force
  }
  foreach ($script in @('install.ps1', 'uninstall.ps1', 'uninstall-cleanup.ps1', 'host-state.ps1', 'host-recovery.ps1', 'restart-host.ps1',
      'host-diagnostics.ps1')) {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot $script) -Destination $stage -Force
  }

  # git is a native executable, so $LASTEXITCODE *is* the contract here - unlike a
  # .ps1 call. The exit code is checked before the output is used.
  $commit = (& git -C $RepoRoot rev-parse HEAD)
  if ($LASTEXITCODE -ne 0) { throw 'git rev-parse HEAD failed' }
  $commit = ([string]$commit).Trim()
  $version = "$productVersion+$($commit.Substring(0, 7))"
  $dirty = (& git -C $RepoRoot status --porcelain)
  if ($LASTEXITCODE -ne 0) { throw 'git status failed' }
  if ($dirty) { throw 'Owner-test package must be built from a clean committed fusion-windows worktree' }

  $pinText = Get-Content -LiteralPath (Join-Path $RepoRoot 'cmake\pins.cmake') -Raw
  . (Join-Path $PSScriptRoot '..\source-pins.ps1')
  . (Join-Path $PSScriptRoot '..\pinned-resource.ps1')
  . (Join-Path $PSScriptRoot 'dictionary-catalog.ps1')
  $dictionaryTag = Get-FusionSourcePin $pinText FUSION_DICTIONARY_RELEASE 'dictionary-v[0-9]+\.[0-9]+\.[0-9]+'
  $dictionaryIndexHash = Get-FusionSourcePin $pinText FUSION_DICTIONARY_INDEX_SHA256 '[0-9a-f]{64}'
  $dictionaryRepository = Get-FusionSourcePin $pinText FUSION_DICTIONARY_REPOSITORY '[a-zA-Z0-9-]+/[a-zA-Z0-9-]+'
  $catalogDir = Join-Path $stage 'bin/settings/dictionary-catalog'
  New-Item -ItemType Directory -Path $catalogDir | Out-Null
  $dictionaryBase = "https://github.com/$dictionaryRepository/releases/download/$dictionaryTag"
  $fetched = Get-PinnedDownload $OutDir "$dictionaryTag-index.json" "$dictionaryBase/index.json" $dictionaryIndexHash
  Copy-Item -LiteralPath $fetched -Destination (Join-Path $catalogDir 'index.json')
  Assert-FusionDictionaryCatalog $catalogDir $PSScriptRoot $productVersion
  $dictionaryRelease = [ordered]@{ repository = $dictionaryRepository; tag = $dictionaryTag; indexSha256 = $dictionaryIndexHash }
  $runtime.vcpkg = Get-FusionCommitPin -Text $pinText -Name FUSION_VCPKG_COMMIT
  $runtime.msvc = '14.51.36231'
  $runtime.windowsSdk = '10.0.26100.0'
  foreach ($pair in @(@('fcitx5','FUSION_FCITX5_COMMIT'),
      @('fcitx5-chinese-addons','FUSION_CHINESE_ADDONS_COMMIT'),
      @('libime','FUSION_LIBIME_COMMIT'))) {
    $runtime[$pair[0]] = Get-FusionCommitPin -Text $pinText -Name $pair[1]
  }
  if (-not $UpstreamRoot) { throw 'The pinned native source root is required to provide corresponding runtime source' }
  foreach ($pair in @(@('fcitx5', 'fcitx5'), @('fcitx5-chinese-addons', 'chineseAddons'), @('libime', 'libime'))) {
    $path = Join-Path $UpstreamRoot $pair[0]
    if (-not (Test-Path -LiteralPath (Join-Path $path '.git'))) { throw "Pinned upstream source checkout missing: $path" }
    $head = (& git -C $path rev-parse HEAD)
    if ($LASTEXITCODE -ne 0) { throw "Unable to identify upstream source HEAD: $path" }
    $expectedRuntimePin = if ($pair[1] -eq 'chineseAddons') { $runtime['fcitx5-chinese-addons'] } else { $runtime[$pair[1]] }
    if (([string]$head).Trim() -ne $expectedRuntimePin) {
      throw "Upstream checkout head does not match pinned source $($pair[1]): $path (expected $expectedRuntimePin, got $(([string]$head).Trim()))"
    }
    $runtime[$pair[1]] = ([string]$head).Trim()
  }

  Assert-FusionEnglishLexicon (Join-Path $stage 'data/fcitx5/pinyin/english_lexicon.tsv') `
    (Join-Path $UpstreamRoot 'fcitx5-chinese-addons/data-licenses/english/manifest.json') $PSScriptRoot

  $files = @()
  # The shipped source-access text has to name the addon revision this package built, and it
  # must not keep a second copy of that value: the checked-in file carries a token, the value
  # comes from cmake/pins.cmake, and the loop above has already required the
  # built checkout to be exactly that revision. The staged copy is rewritten here, before it is
  # hashed, so the manifest covers the text that actually ships.
  $addonRevision = $runtime['fcitx5-chinese-addons']
  $stagedSourceAccess = Join-Path $stage 'licenses\runtime-distribution\SOURCE-ACCESS.txt'
  if (-not (Test-Path -LiteralPath $stagedSourceAccess)) {
    throw "The staged source-access text is missing: $stagedSourceAccess"
  }
  & (Join-Path $PSScriptRoot 'source-access.ps1') -Template $stagedSourceAccess `
    -CoreRevision $runtime.fcitx5 -AddonRevision $addonRevision -LibimeRevision $runtime.libime

  foreach ($file in Get-ChildItem -LiteralPath $stage -Recurse -File | Sort-Object FullName) {
    $relative = $file.FullName.Substring($stage.Length + 1) -replace '\\', '/'
    if ($relative -eq 'package.json') { continue }
    $files += [ordered]@{
      path   = $relative
      size   = $file.Length
      sha256 = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash
    }
  }

  $manifest = [ordered]@{
    package       = 'fusion-windows'
    version       = $Version
    sourceCommit  = $commit
    sourceDirty   = [bool]$dirty
    builtAt       = (Get-Date).ToString('o')
    builtOn       = $env:COMPUTERNAME
    configuration = 'Release'
    runtime       = $runtime
    dictionaryRelease = $dictionaryRelease
    settings      = [ordered]@{
      implementationStatus = 'implemented, compiled and tested against an isolated Host; the window was launched and its pages captured'
      experimentalResult   = 'not owner-installed, not owner-accepted, not registered; owner-test package only'
      defaultClient        = 'Fusion-owned C# + WinUI 3 (fusion-windows src/settings-winui3)'
      defaultClientPath    = 'bin/settings/FusionSettings.exe'
      defaultClientDeployment = 'self-contained .NET 8 + Windows App SDK 2.5.1; needs no runtime installed on the target'
      defaultClientPackages   = @('Microsoft.WindowsAppSDK 2.5.1', 'Microsoft.Windows.SDK.BuildTools 10.0.28000.2705 (build-time only)')
      defaultClientSource     = 'covered by package sourceCommit'
      selectionUi          = 'official InputMethodManager group APIs; Items/0 selected, DefaultIM preserved as fallback'
      applySemantics       = 'official inputmethod/<name> schema and setConfigForInputMethod; only changed fields are submitted, split across the URIs whose schemas describe them'
    }
    layout        = 'bin\ (x64 Host + Tray + TSF DLL + runtime), bin32\ (static-runtime x86 TSF DLL), bin\settings\ (WinUI settings client with its own runtimes), data\, lib\libime\, licenses\, source\'
    files         = $files
  }
  $manifest | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $stage 'package.json') -Encoding UTF8
  # The staged record and the shipped link name one revision, read back from the file that is
  # about to be zipped rather than from the variables that produced it.
  $stagedManifest = Get-Content -LiteralPath (Join-Path $stage 'package.json') -Raw | ConvertFrom-Json
  if ($stagedManifest.runtime.'fcitx5-chinese-addons' -ne $addonRevision) {
    throw "The staged package record does not name the addon revision $addonRevision used to build the runtime"
  }

  if ($stagedManifest.version -cne $version -or $stagedManifest.sourceCommit -cne $commit) {
    throw 'Staged manifest does not match VERSION and HEAD'
  }
  Assert-FusionTipBinary (Join-Path $stage 'bin32\FusionTsf.dll') x86 $productVersion $commit
  Assert-FusionTipBinary (Join-Path $stage 'bin\FusionTsf.dll') x64 $productVersion $commit

  # R58 A4: the package must not ship the builder's machine paths. This scans every
  # staged file, binaries and text, for the WorkRoot, vcpkg root, upstream source
  # root, build directory and user profile path. The guard allowlist is exact: one
  # entry per file, forbidden string, encoding and occurrence count, each with the
  # source-level reason collected in round 2. Any other occurrence is unexpected,
  # and an entry that matches nothing is stale; both fail the package.
  $policy = Get-FusionPackageBuildPathPolicy -ProfileRoot $env:USERPROFILE `
    -BuildDir $BuildDir -UpstreamRoot $UpstreamRoot -VcpkgRoot $VcpkgRoot
  $scan = Test-FusionPackageBuildPaths -PackageRoot $stage -ForbiddenPaths @($policy.ForbiddenRoots + @((Split-Path -Parent (Resolve-Path -LiteralPath $X86Tip).Path))) `
    -AllowedHits $policy.AllowedHits
  Write-Host ("Build-path scan: {0} files; {1} hit(s); {2} allowed; {3} unexpected; {4} stale" -f
    $scan.Scanned, $scan.Hits.Count, $scan.Allowed.Count, $scan.Unexpected.Count, $scan.Stale.Count)
  foreach ($hit in $scan.Allowed) {
    Write-Host ("  allowed {0} [{1} x{2}] {3}: {4}" -f $hit.File, $hit.Encoding, $hit.Count, $hit.Path, $hit.Reason)
  }
  foreach ($hit in $scan.Unexpected) {
    Write-Host ("  UNEXPECTED {0} [{1} x{2}] {3}" -f $hit.File, $hit.Encoding, $hit.Count, $hit.Path) -ForegroundColor Red
  }
  foreach ($hit in $scan.Stale) {
    Write-Host ("  STALE {0} [{1} x{2}] {3}" -f $hit.File, $hit.Encoding, $hit.Count, $hit.Path) -ForegroundColor Red
  }
  if (-not $scan.Ok) {
    throw ("The package contains an unexpected build-machine path ({0}) or a stale allowlist entry ({1}). Fix it at the source or list the exact file, string, encoding and count with a reason." -f $scan.Unexpected.Count, $scan.Stale.Count)
  }

  $zip = Join-Path $OutDir ("fusion-windows-$productVersion.zip")
  if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
  Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zip -CompressionLevel Optimal

  Write-Host "Package: $zip"
  Write-Host ("Zip SHA-256: {0}" -f (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash)
  Write-Host ("Files: {0}; source commit: {1}{2}" -f $files.Count, $commit, $(if ($dirty) { ' (DIRTY WORKING TREE)' } else { '' }))
  Write-Host ("Runtime: {0}" -f $RuntimeIdentity)
  Write-Host '--- package.json ---'
  Get-Content -LiteralPath (Join-Path $stage 'package.json') -Raw | Write-Host
} finally {
  Remove-Item -LiteralPath $temporaryRoot -Recurse -Force -ErrorAction SilentlyContinue
}
