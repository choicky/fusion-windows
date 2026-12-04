param(
  [Parameter(Mandatory = $true)][string]$CatalogDir,
  [Parameter(Mandatory = $true)][string]$PublishDir,
  [Parameter(Mandatory = $true)][string]$WorkRoot
)
$ErrorActionPreference = 'Stop'
$tools = Split-Path -Parent $PSScriptRoot
. (Join-Path $tools 'dictionary-catalog.ps1')
. (Join-Path $tools 'runtime-notices.ps1')
$inventory = Join-Path $tools '../../third_party/runtime-distribution/licenses/publish/RESOLVED-PACKAGES.txt'

Assert-FusionDictionaryCatalog $CatalogDir $tools
Assert-FusionRuntimeNotices $PublishDir $inventory

$caseDir = Join-Path $WorkRoot ('package-check-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $caseDir | Out-Null
try {
  Copy-Item -LiteralPath (Join-Path $CatalogDir 'index.json') -Destination $caseDir
  $lines = @(Get-Content -LiteralPath (Join-Path $CatalogDir 'SHA256SUMS'))
  $lines[0] = ('0' * 64) + $lines[0].Substring(64)
  $lines | Set-Content -Encoding Ascii -LiteralPath (Join-Path $caseDir 'SHA256SUMS')
  try { Assert-FusionDictionaryCatalog $caseDir $tools }
  catch {
    if ($_.Exception.Message -ne 'Staged dictionary catalog failed validation') { throw }
    $catalogRejected = $true
  }
  if (!$catalogRejected) { throw 'The package step accepted an inconsistent staged pair' }

  $changed = Join-Path $caseDir 'RESOLVED-PACKAGES.txt'
  (Get-Content -LiteralPath $inventory) -replace '^Microsoft.Web.WebView2 \S+', 'Microsoft.Web.WebView2 0.0.0' |
    Set-Content -LiteralPath $changed
  try { Assert-FusionRuntimeNotices $PublishDir $changed }
  catch {
    if ($_.Exception.Message -notlike 'Runtime notice inventory mismatch.*') { throw }
    $graphRejected = $true
  }
  if (!$graphRejected) { throw 'The package step accepted a stale notice inventory' }
  Write-Host 'PASS 4 package resource checks'
} finally {
  $resolved = (Resolve-Path -LiteralPath $caseDir).Path
  $root = (Resolve-Path -LiteralPath $WorkRoot).Path.TrimEnd('\') + '\'
  if (!$resolved.StartsWith($root, [StringComparison]::OrdinalIgnoreCase)) { throw 'Scratch path escaped work root' }
  Remove-Item -LiteralPath $resolved -Force -Recurse
}
