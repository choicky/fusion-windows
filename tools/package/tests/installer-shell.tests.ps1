# The NSIS path arguments rely on Windows PowerShell 5.1 native argument handling.
$ErrorActionPreference = 'Stop'
$installer = Join-Path $PSScriptRoot '..\..\installer\build-installer.ps1'
$tokens = $null
$errors = $null
$ast = [System.Management.Automation.Language.Parser]::ParseFile(
  $installer, [ref]$tokens, [ref]$errors)
if ($errors.Count -ne 0) { throw 'The installer entry script has parse errors.' }
if ($null -eq $ast.ScriptRequirements -or
    $ast.ScriptRequirements.RequiredPSEditions -notcontains 'Desktop') {
  throw 'The installer entry script must require Windows PowerShell 5.1 (Desktop).'
}
Write-Host 'PASS installer entry requires Windows PowerShell 5.1 (Desktop).'
