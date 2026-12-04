function Assert-FusionDictionaryCatalog {
  param([string]$CatalogDir, [string]$ToolsRoot)

  $project = Join-Path $ToolsRoot 'catalog-check/CatalogCheck.csproj'
  & dotnet run --project $project --configuration Release --  (Join-Path $CatalogDir 'index.json') (Join-Path $CatalogDir 'SHA256SUMS')
  if ($LASTEXITCODE -ne 0) {
    throw 'Staged dictionary catalog failed validation'
  }
}
