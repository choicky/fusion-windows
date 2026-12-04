# The restore graph includes packages contributing native/build-selected runtime files
# which the generated .deps.json omits. The latter supplies the SDK runtime packs.
function Assert-FusionRuntimeNotices {
  param([string]$PublishDir, [string]$InventoryPath)

  $assets = Get-Content -LiteralPath (Join-Path $PublishDir 'fusion-publish.assets.json') -Raw | ConvertFrom-Json
  $deps = Get-Content -LiteralPath (Join-Path $PublishDir 'FusionSettings.deps.json') -Raw | ConvertFrom-Json
  $resolved = @{}
  $buildTools = @('Microsoft.Windows.SDK.BuildTools', 'Microsoft.Windows.SDK.BuildTools.MSIX')
  $runtimeId = ($deps.runtimeTarget.name -split '/', 2)[1]
  if (-not $runtimeId) { throw 'Settings publish has no runtime identifier' }
  $targets = @($assets.targets.PSObject.Properties | Where-Object { $_.Name.EndsWith('/' + $runtimeId, [StringComparison]::Ordinal) })
  if ($targets.Count -ne 1) { throw "Settings publish has no unique restore target for $runtimeId" }
  foreach ($library in $targets[0].Value.PSObject.Properties) {
    if ($library.Value.type -ne 'package') { continue }
    $name, $version = $library.Name.Split('/')
    if ($name -notin $buildTools) { $resolved["$name $version"] = $true }
  }
  foreach ($library in $deps.libraries.PSObject.Properties) {
    if ($library.Value.type -notin @('package', 'runtimepack')) { continue }
    $name, $version = $library.Name.Split('/')
    if ($library.Value.type -eq 'runtimepack') { $name = $name -creplace '^runtimepack\.', '' }
    $resolved["$name $version"] = $true
  }
  $recorded = @{}
  foreach ($line in Get-Content -LiteralPath $InventoryPath) {
    if ($line -notmatch '^([^\s]+ [^\s]+) - .+$' -or $recorded.ContainsKey($Matches[1])) {
      throw "Invalid runtime notice inventory entry: $line"
    }
    $recorded[$Matches[1]] = $true
  }
  $missing = @($resolved.Keys | Where-Object { -not $recorded.ContainsKey($_) } | Sort-Object)
  $stale = @($recorded.Keys | Where-Object { -not $resolved.ContainsKey($_) } | Sort-Object)
  if ($missing.Count -or $stale.Count -or -not $resolved.Count) {
    throw "Runtime notice inventory mismatch. Missing: $($missing -join ', '); stale: $($stale -join ', ')"
  }
}
