param(
  [Parameter(Mandatory = $true)][string]$CatalogDir,
  [Parameter(Mandatory = $true)][string]$PublishDir,
  [Parameter(Mandatory = $true)][string]$WorkRoot,
  [Parameter(Mandatory = $true)][string]$PackagedLexicon,
  [Parameter(Mandatory = $true)][string]$PinnedEnglishManifest,
  [string]$CheckerPath,
  [string]$DotnetExe = 'dotnet'
)
$ErrorActionPreference = 'Stop'
$tools = Split-Path -Parent $PSScriptRoot
. (Join-Path $tools 'dictionary-catalog.ps1')
. (Join-Path $tools 'runtime-notices.ps1')
$inventory = Join-Path $tools '../../third_party/runtime-distribution/licenses/publish/RESOLVED-PACKAGES.txt'

$productVersion = (Get-Content -LiteralPath (Join-Path $tools '../../VERSION') -Raw).Trim()
Assert-FusionDictionaryCatalog $CatalogDir $tools $productVersion -CheckerPath $CheckerPath -DotnetExe $DotnetExe
Assert-FusionRuntimeNotices $PublishDir $inventory
Assert-FusionEnglishLexicon $PackagedLexicon $PinnedEnglishManifest $tools -CheckerPath $CheckerPath -DotnetExe $DotnetExe

$caseDir = Join-Path $WorkRoot ('package-check-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $caseDir | Out-Null
try {
  Copy-Item -LiteralPath (Join-Path $CatalogDir 'index.json') -Destination $caseDir
  $changedIndex = Join-Path $caseDir 'index.json'
  $index = Get-Content -LiteralPath $changedIndex -Raw -Encoding UTF8 | ConvertFrom-Json
  $index.dictionaries[0].notice_sha256 = 'invalid'
  $index | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $changedIndex -Encoding UTF8
  try { Assert-FusionDictionaryCatalog $caseDir $tools $productVersion -CheckerPath $CheckerPath -DotnetExe $DotnetExe }
  catch {
    if ($_.Exception.Message -ne 'Staged dictionary catalog failed validation') { throw }
    $catalogRejected = $true
  }
  if (!$catalogRejected) { throw 'The package step accepted a malformed staged index' }

  $changed = Join-Path $caseDir 'RESOLVED-PACKAGES.txt'
  (Get-Content -LiteralPath $inventory) -replace '^Microsoft.Web.WebView2 \S+', 'Microsoft.Web.WebView2 0.0.0' |
    Set-Content -LiteralPath $changed
  try { Assert-FusionRuntimeNotices $PublishDir $changed }
  catch {
    if ($_.Exception.Message -notlike 'Runtime notice inventory mismatch.*') { throw }
    $graphRejected = $true
  }
  if (!$graphRejected) { throw 'The package step accepted a stale notice inventory' }
  $wrongManifest = Join-Path $caseDir 'english-manifest.json'
  $english = Get-Content -LiteralPath $PinnedEnglishManifest -Raw -Encoding UTF8 | ConvertFrom-Json
  $english.entries++
  $english | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $wrongManifest -Encoding UTF8
  try { Assert-FusionEnglishLexicon $PackagedLexicon $wrongManifest $tools -CheckerPath $CheckerPath -DotnetExe $DotnetExe }
  catch {
    if ($_.Exception.Message -ne 'Packaged English lexicon entry count check failed') { throw }
    $englishRejected = $true
  }
  if (!$englishRejected) { throw 'The package step accepted a mismatched English lexicon count' }
  Write-Host 'PASS 6 package resource checks'
} finally {
  $resolved = (Resolve-Path -LiteralPath $caseDir).Path
  $root = (Resolve-Path -LiteralPath $WorkRoot).Path.TrimEnd('\') + '\'
  if (!$resolved.StartsWith($root, [StringComparison]::OrdinalIgnoreCase)) { throw 'Scratch path escaped work root' }
  Remove-Item -LiteralPath $resolved -Force -Recurse
}
