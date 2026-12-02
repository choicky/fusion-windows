# Stage 6 WP4 A4: assemble an owner-only test package from a fresh Release build.
#
# The package is a zip whose root maps directly onto the installed version
# directory (C:\Program Files\Fcitx5 Fusion\<version>\):
#
#   bin\        FusionHost.exe, FusionTray.exe, FusionTsf.dll, FusionFcitxHost.dll and every
#               runtime DLL the Host loads (all beside the executable, so no PATH
#               change is needed and Fcitx resolves its data from ..\data)
#   data\       fcitx5\ (addon/input-method definitions, pinyin data) + libime\
#   lib\libime\ zh_CN.lm
#   tools\      register.ps1 / unregister.ps1 / check-state.ps1 (reused as-is)
#   install.ps1, uninstall.ps1
#   package.json  manifest: version, source commit, runtime identity and the
#                 SHA-256 of every file
#
# No MSI, no installer toolchain, no signing: the owner-only test package decided
# with U4 at WP8. Versions are provisional test identifiers, not a versioning
# policy.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File build-package.ps1 `
#     -Version 0.0.0-wp4.1+572fdb9 -BuildDir <release-build-dir>

param(
  [Parameter(Mandatory = $true)][string]$Version,
  [Parameter(Mandatory = $true)][string]$BuildDir,
  [string]$RuntimeIdentity = 'runtime-wp3-20261018',
  [string]$UpstreamRoot = '',
  # The published WinUI settings client (dotnet publish output). It ships in its own
  # folder because it carries the .NET and Windows App SDK runtimes, which must not be
  # merged into bin\ beside the Host's and the Qt client's DLLs.
  [string]$SettingsAppDir = '',
  [string]$SettingsSourceRoot = '',
  [string]$VcpkgRoot = '',
  [string]$OutDir = '',
  [string]$RepoRoot = ''
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
. (Join-Path $PSScriptRoot 'package-guard.ps1')

if ($Version -notmatch '^[0-9A-Za-z][0-9A-Za-z.+-]*$') {
  throw "Version must be a plain identifier (letters, digits, dot, plus, hyphen): $Version"
}
if (-not $RepoRoot) { $RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path }
$BuildDir = (Resolve-Path -LiteralPath $BuildDir).Path
if (-not $OutDir) { $OutDir = Join-Path $RepoRoot 'build-packages' }
New-Item -ItemType Directory -Force $OutDir | Out-Null

$binDir = Join-Path $BuildDir 'bin'
$dataDir = Join-Path $BuildDir 'data'
$libDir = Join-Path $BuildDir 'lib'
foreach ($required in @(
    (Join-Path $binDir 'FusionHost.exe'),
    (Join-Path $binDir 'FusionTray.exe'),
    (Join-Path $binDir 'FusionTsf.dll'),
    (Join-Path $binDir 'FusionFcitxHost.dll'),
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

  # bin: the Host, the TSF DLL, the Host's own module and every runtime DLL. The
  # post-build step already staged the runtime beside the binaries, so this is
  # exactly the set the Host resolves without any PATH change (A3). Test
  # executables and the development activation helper are not product files and
  # are deliberately left out.
  foreach ($file in Get-ChildItem -LiteralPath $binDir -File -Filter '*.dll') {
    Copy-Item -LiteralPath $file.FullName -Destination (Join-Path $stage 'bin') -Force
  }
  # The Qt settings client is the rollback path. It is included when the Release build has
  # it; a build configured with FUSION_WITH_SETTINGS_UI=OFF ships only the WinUI client,
  # which is the default entry point either way.
  $qtSettingsExe = Join-Path $binDir 'FusionSettings.exe'
  $includeQtSettings = Test-Path -LiteralPath $qtSettingsExe
  foreach ($name in @('FusionHost.exe', 'FusionTray.exe')) {
    Copy-Item -LiteralPath (Join-Path $binDir $name) -Destination (Join-Path $stage 'bin') -Force
  }
  if ($includeQtSettings) {
    Copy-Item -LiteralPath $qtSettingsExe -Destination (Join-Path $stage 'bin') -Force
  }
  foreach ($name in @('FusionHost.exe', 'FusionTray.exe', 'FusionTsf.dll', 'FusionFcitxHost.dll')) {
    if (-not (Test-Path -LiteralPath (Join-Path $stage "bin\$name"))) {
      throw "Release build did not produce bin\$name"
    }
  }
  if ($includeQtSettings) {
    # Its Qt runtime is only staged when the client is actually shipped.
    $qtPluginsCheck = Join-Path $binDir 'plugins\platforms\qwindows.dll'
    if (-not (Test-Path -LiteralPath $qtPluginsCheck)) {
      throw "the Release build has FusionSettings.exe but not Qt's platform plugin: $qtPluginsCheck"
    }
  }
  # bin\settings: the WinUI client, and the default settings entry point for the tray and
  # the Start Menu shortcut. The Qt client stays at bin\FusionSettings.exe as the rollback
  # path; nothing links to it, so there is only one "Settings" entry.
  if (-not $SettingsAppDir) {
    throw 'SettingsAppDir is required: pass the published WinUI settings client folder'
  }
  $settingsApp = (Resolve-Path -LiteralPath $SettingsAppDir).Path
  foreach ($requiredAppFile in @('FusionSettings.exe', 'FusionSettings.dll', 'hostfxr.dll')) {
    if (-not (Test-Path -LiteralPath (Join-Path $settingsApp $requiredAppFile))) {
      throw "the published settings client is missing $requiredAppFile ($settingsApp)"
    }
  }
  Copy-Item -LiteralPath $settingsApp -Destination (Join-Path $stage 'bin\settings') -Recurse -Force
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

  if ($includeQtSettings) {
    $qtPlugins = Join-Path $binDir 'plugins'
    Copy-Item -LiteralPath $qtPlugins -Destination (Join-Path $stage 'bin\plugins') -Recurse -Force
    $qtConf = Join-Path $binDir 'qt.conf'
    if (-not (Test-Path -LiteralPath $qtConf)) { throw 'Release build did not stage bin\qt.conf' }
    Copy-Item -LiteralPath $qtConf -Destination (Join-Path $stage 'bin\qt.conf') -Force
  }

  # data/ and lib/libime: the Fcitx data root the runtime resolves from ..\data.
  Copy-Item -LiteralPath $dataDir -Destination (Join-Path $stage 'data') -Recurse -Force
  # The build stages the Host's catalogs under bin\data\locale, while the package
  # keeps Fcitx data at data\locale. Copy file by file so the existing language
  # directories are merged: copying the directory itself would nest
  # data\locale\locale, and a wildcard under -LiteralPath would copy nothing.
  $builtLocale = Join-Path $binDir 'data\locale'
  if (Test-Path -LiteralPath $builtLocale) {
    $packagedLocale = Join-Path $stage 'data\locale'
    foreach ($file in Get-ChildItem -LiteralPath $builtLocale -Recurse -File) {
      $relative = $file.FullName.Substring($builtLocale.Length).TrimStart('\')
      $target = Join-Path $packagedLocale $relative
      New-Item -ItemType Directory -Force (Split-Path -Parent $target) | Out-Null
      Copy-Item -LiteralPath $file.FullName -Destination $target -Force
    }
  }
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
    $runtime.sourceAccess = 'source/runtime/*-source.zip (pinned source)'
    $runtime.buildInstructions = 'licenses/settings-ui/SOURCE-ACCESS.txt'
  }

  # Package the exact upstream Chinese translation catalogs used by the Host and
  # build the settings catalog from its pinned upstream .po file.
  # The Host and engine catalogs always ship. The settings catalog belongs to the Qt
  # client, so it is only built when that client is included and its source tree is given.
  if ($includeQtSettings -and (-not $SettingsSourceRoot -or
      -not (Test-Path -LiteralPath (Join-Path $SettingsSourceRoot 'fcitx5-configtool\po\fcitx5-configtool\zh_CN.po')))) {
    throw 'Pass the patch-applied pinned settings source tree as -SettingsSourceRoot'
  }
  if (-not $VcpkgRoot) { throw 'Pass the pinned vcpkg root as -VcpkgRoot to locate msgfmt.exe' }
  if (-not $UpstreamRoot) { throw 'Pass the pinned Fcitx upstream source root as -UpstreamRoot for the translation catalog' }
  $msgfmt = Join-Path $VcpkgRoot 'installed\x64-windows\tools\gettext\bin\msgfmt.exe'
  if (-not (Test-Path -LiteralPath $msgfmt)) { throw "Pinned gettext msgfmt.exe not found: $msgfmt" }
  $localeDir = Join-Path $stage 'data\locale\zh_CN\LC_MESSAGES'
  New-Item -ItemType Directory -Force $localeDir | Out-Null
  # The unary comma keeps each entry as a pair; without it @() unrolls a single pair into
  # two strings and the loop below would index the first character of the path.
  $catalogs = @()
  $catalogs += , @((Join-Path $UpstreamRoot 'fcitx5-chinese-addons\po\zh_CN.po'), 'fcitx5-chinese-addons.mo')
  if ($includeQtSettings -and $SettingsSourceRoot) {
    $catalogs += , @((Join-Path $SettingsSourceRoot 'fcitx5-configtool\po\fcitx5-configtool\zh_CN.po'), 'fcitx5-configtool.mo')
  }
  foreach ($translation in $catalogs) {
    if (-not (Test-Path -LiteralPath $translation[0])) { throw "Pinned translation source missing: $($translation[0])" }
    $oldPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { & $msgfmt -o (Join-Path $localeDir $translation[1]) $translation[0] }
    finally { $ErrorActionPreference = $oldPreference }
    if ($LASTEXITCODE -ne 0) { throw "msgfmt failed for $($translation[0]) with exit $LASTEXITCODE" }
  }

  # Ship scoped notices and the reproducible source patch inputs, not build binaries
  # or the full upstream repositories. SOURCE-ACCESS.txt names exact upstream revisions; the
  # addon revision is written into the staged copy below from the pin the runtime was built at.
  $noticeRoot = Join-Path $RepoRoot 'third_party\settings-ui'
  if (-not (Test-Path -LiteralPath (Join-Path $noticeRoot 'SOURCE-ACCESS.txt'))) {
    throw "Settings source-access and license notices are missing: $noticeRoot"
  }
  Copy-Item -LiteralPath $noticeRoot -Destination (Join-Path $stage 'licenses\settings-ui') -Recurse -Force
  New-Item -ItemType Directory -Force (Join-Path $stage 'source\settings-patches') | Out-Null
  foreach ($patch in @('fcitx5-qt.patch')) {
    Copy-Item -LiteralPath (Join-Path $RepoRoot "cmake\patches\settings\$patch") `
      -Destination (Join-Path $stage "source\settings-patches\$patch") -Force
  }

  # Reuse the existing registration scripts instead of duplicating their logic.
  foreach ($script in @('register.ps1', 'unregister.ps1', 'check-state.ps1')) {
    Copy-Item -LiteralPath (Join-Path $RepoRoot "tools\tsf\$script") -Destination (Join-Path $stage 'tools') -Force
  }
  foreach ($script in @('install.ps1', 'uninstall.ps1', 'host-state.ps1', 'restart-host.ps1',
      'host-diagnostics.ps1')) {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot $script) -Destination $stage -Force
  }

  # git is a native executable, so $LASTEXITCODE *is* the contract here - unlike a
  # .ps1 call. The exit code is checked before the output is used.
  $commit = (& git -C $RepoRoot rev-parse HEAD)
  if ($LASTEXITCODE -ne 0) { throw 'git rev-parse HEAD failed' }
  $commit = ([string]$commit).Trim()
  $dirty = (& git -C $RepoRoot status --porcelain)
  if ($LASTEXITCODE -ne 0) { throw 'git status failed' }
  if ($dirty) { throw 'Owner-test package must be built from a clean committed fusion-windows worktree' }

  $settingsPins = Get-Content -LiteralPath (Join-Path $RepoRoot 'cmake\settings-ui\versions.cmake') -Raw
  # `[ \t\r]*$` keeps the anchors working on a CRLF checkout, which is what a normal
  # fresh Windows clone produces with `core.autocrlf=true`.
  $vcpkgMatch = [Regex]::Match($settingsPins, '(?m)^set\(FUSION_SETTINGS_VCPKG_COMMIT "([0-9a-f]{40})"\)[ \t\r]*$')
  if (-not $vcpkgMatch.Success) { throw 'Missing exact vcpkg commit pin' }
  $runtime.vcpkg = $vcpkgMatch.Groups[1].Value
  $runtime.msvc = '14.51.36231'
  $runtime.windowsSdk = '10.0.26100.0'
  foreach ($pair in @(@('fcitx5-configtool','FUSION_SETTINGS_CONFIGTOOL_COMMIT'),
      @('fcitx5-qt','FUSION_SETTINGS_FCITXQT_COMMIT'),
      @('fcitx5','FUSION_SETTINGS_FCITX5_COMMIT'),
      @('fcitx5-chinese-addons','FUSION_SETTINGS_CHINESE_ADDONS_COMMIT'),
      @('libime','FUSION_SETTINGS_LIBIME_COMMIT'))) {
    $match = [Regex]::Match($settingsPins, '(?m)^set\(' + [Regex]::Escape($pair[1]) + ' "([0-9a-f]{40})"\)[ \t\r]*$')
    if (-not $match.Success) { throw "Missing settings source pin $($pair[1])" }
    $runtime[$pair[0]] = $match.Groups[1].Value
  }
  # Qt is only a runtime dependency when the configtool-derived client is actually shipped.
  if ($includeQtSettings) {
    $runtime.qt = '6.8.3 win64_msvc2022_64'
  }

  $runtime.ecm = '6.30.0 build-time only'
  # The settings manifest below records the fork revision the settings executable was
  # actually built from. Read it from the same pin file the build reads, so the manifest
  # cannot drift from versions.cmake the way a literal did.
  $configtoolRepository = [Regex]::Match($settingsPins, '(?m)^set\(FUSION_SETTINGS_CONFIGTOOL_REPOSITORY "([^"]+)"\)[ \t\r]*$')
  if (-not $configtoolRepository.Success) { throw 'Missing maintained configtool fork repository pin' }
  $configtoolBranch = [Regex]::Match($settingsPins, '(?m)^set\(FUSION_SETTINGS_CONFIGTOOL_BRANCH "([^"]+)"\)[ \t\r]*$')
  $configtoolBranchName = if ($configtoolBranch.Success) { $configtoolBranch.Groups[1].Value } else { 'windows/fusion-settings' }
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

  $files = @()
  # The shipped source-access text has to name the addon revision this package built, and it
  # must not keep a second copy of that value: the checked-in file carries a token, the value
  # comes from cmake/settings-ui/versions.cmake, and the loop above has already required the
  # built checkout to be exactly that revision. The staged copy is rewritten here, before it is
  # hashed, so the manifest covers the text that actually ships.
  $addonRevision = $runtime['fcitx5-chinese-addons']
  $stagedSourceAccess = Join-Path $stage 'licenses\settings-ui\SOURCE-ACCESS.txt'
  if (-not (Test-Path -LiteralPath $stagedSourceAccess)) {
    throw "The staged source-access text is missing: $stagedSourceAccess"
  }
  & (Join-Path $PSScriptRoot 'source-access.ps1') -Template $stagedSourceAccess -AddonRevision $addonRevision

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
      qtClient             = if ($includeQtSettings) {
        [ordered]@{
          included  = $true
          path      = 'bin/FusionSettings.exe'
          role      = 'rollback path only; no shortcut or tray action targets it'
          repository = $configtoolRepository.Groups[1].Value
          branch     = $configtoolBranchName
          commit     = $runtime['fcitx5-configtool']
          sourceAccess = 'licenses/settings-ui/SOURCE-ACCESS.txt'
        }
      } else {
        [ordered]@{
          included = $false
          reason   = 'this build has FUSION_WITH_SETTINGS_UI=OFF, so no configtool-derived executable was produced'
          rollback = 'use the previous package (fusion-0.0.0-wp7+d095a44.zip), which ships the Qt client as its settings entry'
        }
      }
    }
    layout        = if ($includeQtSettings) {
      'bin\ (Host + Tray + TSF DLL + runtime + Qt client and plugins), bin\settings\ (WinUI settings client with its own runtimes), Fcitx data under bin\data\, lib\libime\, licenses\, source\'
    } else {
      'bin\ (Host + Tray + TSF DLL + runtime; no Qt client in this package), bin\settings\ (WinUI settings client with its own runtimes), Fcitx data under bin\data\, lib\libime\, licenses\, source\'
    }
    files         = $files
  }
  $manifest | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $stage 'package.json') -Encoding UTF8
  # The staged record and the shipped link name one revision, read back from the file that is
  # about to be zipped rather than from the variables that produced it.
  $stagedManifest = Get-Content -LiteralPath (Join-Path $stage 'package.json') -Raw | ConvertFrom-Json
  if ($stagedManifest.runtime.'fcitx5-chinese-addons' -ne $addonRevision) {
    throw "The staged package record does not name the addon revision $addonRevision used to build the runtime"
  }

  # R58 A4: the package must not ship the builder's machine paths. This scans every
  # staged file, binaries and text, for the WorkRoot, vcpkg root, upstream source
  # root, build directory and user profile path. The allowlist below is exact: one
  # entry per file, forbidden string, encoding and occurrence count, each with the
  # source-level reason collected in round 2. Any other occurrence is unexpected,
  # and an entry that matches nothing is stale; both fail the package.
  $profilePath = $env:USERPROFILE
  $profileSlash = $profilePath.Replace([char]92, [char]47)
  $workRoot = Split-Path -Parent $UpstreamRoot
  $workRootSlash = $workRoot.Replace([char]92, [char]47)
  $vcpkgSlash = $VcpkgRoot.Replace([char]92, [char]47)
  $upstreamSlash = $UpstreamRoot.Replace([char]92, [char]47)
  $forbiddenRoots = @($profilePath, $BuildDir, $VcpkgRoot, $UpstreamRoot, $workRoot)

  # The readers behind each allowed string, with the round-2 citations.
  $reasonLogFile = 'FCITX_LOG/FCITX_ASSERT (fcitx-utils/log.h, macros.h) and kenlm UTIL_THROW (kenlm/util/exception.hh) embed __FILE__ in log and exception text; no code reads it to locate data.'
  $reasonLibimeModel = 'LIBIME_INSTALL_LIBDATADIR (libime/CMakeLists.txt); DefaultLanguageModelResolver::languageModelFileNameForLanguage (src/libime/core/languagemodel.cpp) reads it only when LIBIME_MODEL_DIRS is unset, and the Host sets that to lib/libime (src/host/package_paths.cpp).'
  $reasonLegacyPaths = 'FCITX_INSTALL_* table of the legacy StandardPath::fcitxPath (fcitx-utils/standardpath.cpp); only IconTheme and the deprecated ini parser read it, neither on the headless Host path: no UI addon is enabled and Fusion renders its own text.'
  $reasonLibimeDicts = 'LIBIME_INSTALL_PKGDATADIR fallbacks for data/libime/sc.dict and extb.dict (im/pinyin/pinyin.cpp, PinyinEngine); used only when the package data is missing, and the package ships both files.'
  $reasonPdbPath = 'CodeView (RSDS) record of a vcpkg-built runtime DLL: the PDB path of the build tree, debug metadata, never read to locate data.'
  $reasonIntl = 'gettext libintl compile-time default locale and library directories; every domain the product uses is bound with bindtextdomain (fcitx-utils/i18n.cpp), which overrides the defaults.'
  $allowedHits = @(
    [pscustomobject]@{ File = 'bin/IMECore.dll'; Path = $profilePath; Encoding = 'ascii/utf-8'; Count = 18; Reason = $reasonLogFile },
    [pscustomobject]@{ File = 'bin/IMECore.dll'; Path = $workRoot; Encoding = 'ascii/utf-8'; Count = 18; Reason = $reasonLogFile },
    [pscustomobject]@{ File = 'bin/IMECore.dll'; Path = $UpstreamRoot; Encoding = 'ascii/utf-8'; Count = 18; Reason = $reasonLogFile },
    [pscustomobject]@{ File = 'bin/IMECore.dll'; Path = $profileSlash; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonLibimeModel },
    [pscustomobject]@{ File = 'bin/IMECore.dll'; Path = $workRootSlash; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonLibimeModel },
    [pscustomobject]@{ File = 'bin/IMEPinyin.dll'; Path = $profilePath; Encoding = 'ascii/utf-8'; Count = 2; Reason = $reasonLogFile },
    [pscustomobject]@{ File = 'bin/IMEPinyin.dll'; Path = $workRoot; Encoding = 'ascii/utf-8'; Count = 2; Reason = $reasonLogFile },
    [pscustomobject]@{ File = 'bin/IMEPinyin.dll'; Path = $UpstreamRoot; Encoding = 'ascii/utf-8'; Count = 2; Reason = $reasonLogFile },
    [pscustomobject]@{ File = 'bin/IMETable.dll'; Path = $profilePath; Encoding = 'ascii/utf-8'; Count = 2; Reason = $reasonLogFile },
    [pscustomobject]@{ File = 'bin/IMETable.dll'; Path = $workRoot; Encoding = 'ascii/utf-8'; Count = 2; Reason = $reasonLogFile },
    [pscustomobject]@{ File = 'bin/IMETable.dll'; Path = $UpstreamRoot; Encoding = 'ascii/utf-8'; Count = 2; Reason = $reasonLogFile },
    [pscustomobject]@{ File = 'bin/Fcitx5Core.dll'; Path = $profilePath; Encoding = 'ascii/utf-8'; Count = 7; Reason = $reasonLogFile },
    [pscustomobject]@{ File = 'bin/Fcitx5Core.dll'; Path = $workRoot; Encoding = 'ascii/utf-8'; Count = 7; Reason = $reasonLogFile },
    [pscustomobject]@{ File = 'bin/Fcitx5Core.dll'; Path = $UpstreamRoot; Encoding = 'ascii/utf-8'; Count = 7; Reason = $reasonLogFile },
    [pscustomobject]@{ File = 'bin/Fcitx5Utils.dll'; Path = $profilePath; Encoding = 'ascii/utf-8'; Count = 4; Reason = $reasonLogFile },
    [pscustomobject]@{ File = 'bin/Fcitx5Utils.dll'; Path = $workRoot; Encoding = 'ascii/utf-8'; Count = 4; Reason = $reasonLogFile },
    [pscustomobject]@{ File = 'bin/Fcitx5Utils.dll'; Path = $UpstreamRoot; Encoding = 'ascii/utf-8'; Count = 4; Reason = $reasonLogFile },
    [pscustomobject]@{ File = 'bin/Fcitx5Utils.dll'; Path = $profileSlash; Encoding = 'ascii/utf-8'; Count = 7; Reason = $reasonLegacyPaths },
    [pscustomobject]@{ File = 'bin/Fcitx5Utils.dll'; Path = $workRootSlash; Encoding = 'ascii/utf-8'; Count = 7; Reason = $reasonLegacyPaths },
    [pscustomobject]@{ File = 'bin/FusionFcitxHost.dll'; Path = $profilePath; Encoding = 'ascii/utf-8'; Count = 3; Reason = $reasonLogFile },
    [pscustomobject]@{ File = 'bin/FusionFcitxHost.dll'; Path = $workRoot; Encoding = 'ascii/utf-8'; Count = 3; Reason = $reasonLogFile },
    [pscustomobject]@{ File = 'bin/FusionFcitxHost.dll'; Path = $UpstreamRoot; Encoding = 'ascii/utf-8'; Count = 3; Reason = $reasonLogFile },
    [pscustomobject]@{ File = 'bin/FusionFcitxHost.dll'; Path = $profileSlash; Encoding = 'ascii/utf-8'; Count = 2; Reason = $reasonLibimeDicts },
    [pscustomobject]@{ File = 'bin/FusionFcitxHost.dll'; Path = $workRootSlash; Encoding = 'ascii/utf-8'; Count = 2; Reason = $reasonLibimeDicts },
    [pscustomobject]@{ File = 'bin/boost_container-vc145-mt-x64-1_92.dll'; Path = $profilePath; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/boost_container-vc145-mt-x64-1_92.dll'; Path = $workRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/boost_container-vc145-mt-x64-1_92.dll'; Path = $VcpkgRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/boost_iostreams-vc145-mt-x64-1_92.dll'; Path = $profilePath; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/boost_iostreams-vc145-mt-x64-1_92.dll'; Path = $workRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/boost_iostreams-vc145-mt-x64-1_92.dll'; Path = $VcpkgRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/boost_random-vc145-mt-x64-1_92.dll'; Path = $profilePath; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/boost_random-vc145-mt-x64-1_92.dll'; Path = $workRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/boost_random-vc145-mt-x64-1_92.dll'; Path = $VcpkgRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/charset-1.dll'; Path = $profilePath; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/charset-1.dll'; Path = $workRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/charset-1.dll'; Path = $VcpkgRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/getopt.dll'; Path = $profilePath; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/getopt.dll'; Path = $workRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/getopt.dll'; Path = $VcpkgRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/iconv-2.dll'; Path = $profilePath; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/iconv-2.dll'; Path = $workRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/iconv-2.dll'; Path = $VcpkgRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/intl-8.dll'; Path = $profilePath; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/intl-8.dll'; Path = $workRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/intl-8.dll'; Path = $VcpkgRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/intl-8.dll'; Path = $profileSlash; Encoding = 'ascii/utf-8'; Count = 2; Reason = $reasonIntl },
    [pscustomobject]@{ File = 'bin/intl-8.dll'; Path = $workRootSlash; Encoding = 'ascii/utf-8'; Count = 2; Reason = $reasonIntl },
    [pscustomobject]@{ File = 'bin/intl-8.dll'; Path = $vcpkgSlash; Encoding = 'ascii/utf-8'; Count = 2; Reason = $reasonIntl },
    [pscustomobject]@{ File = 'bin/pkgconf-8.dll'; Path = $profilePath; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/pkgconf-8.dll'; Path = $workRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/pkgconf-8.dll'; Path = $VcpkgRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/pthreadVC3.dll'; Path = $profilePath; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/pthreadVC3.dll'; Path = $workRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/pthreadVC3.dll'; Path = $VcpkgRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/pthreadVCE3.dll'; Path = $profilePath; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/pthreadVCE3.dll'; Path = $workRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/pthreadVCE3.dll'; Path = $VcpkgRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/pthreadVSE3.dll'; Path = $profilePath; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/pthreadVSE3.dll'; Path = $workRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/pthreadVSE3.dll'; Path = $VcpkgRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/uv.dll'; Path = $profilePath; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/uv.dll'; Path = $workRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/uv.dll'; Path = $VcpkgRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/zstd.dll'; Path = $profilePath; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/zstd.dll'; Path = $workRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath },
    [pscustomobject]@{ File = 'bin/zstd.dll'; Path = $VcpkgRoot; Encoding = 'ascii/utf-8'; Count = 1; Reason = $reasonPdbPath }
  )
  $scan = Test-FusionPackageBuildPaths -PackageRoot $stage -ForbiddenPaths $forbiddenRoots `
    -AllowedHits $allowedHits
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

  $zip = Join-Path $OutDir ("fusion-$Version.zip")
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
