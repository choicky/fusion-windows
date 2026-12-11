function Assert-FusionDictionaryCatalog {
  param([string]$CatalogDir, [string]$ToolsRoot, [string]$ProductVersion,
        [string]$CheckerPath, [string]$DotnetExe = 'dotnet')

  $project = Join-Path $ToolsRoot 'catalog-check/CatalogCheck.csproj'
  if ($CheckerPath) {
    & $DotnetExe $CheckerPath (Join-Path $CatalogDir 'index.json') $ProductVersion
  } else {
    & dotnet run --project $project --configuration Release --  (Join-Path $CatalogDir 'index.json') $ProductVersion
  }
  if ($LASTEXITCODE -ne 0) {
    throw 'Staged dictionary catalog failed validation'
  }
}

function Assert-FusionEnglishLexicon {
  param([string]$Lexicon, [string]$Manifest, [string]$ToolsRoot,
        [string]$CheckerPath, [string]$DotnetExe = 'dotnet')

  $project = Join-Path $ToolsRoot 'catalog-check/CatalogCheck.csproj'
  if ($CheckerPath) {
    & $DotnetExe $CheckerPath --english-count $Lexicon $Manifest
  } else {
    & dotnet run --project $project --configuration Release -- --english-count $Lexicon $Manifest
  }
  if ($LASTEXITCODE -ne 0) { throw 'Packaged English lexicon entry count check failed' }
}
