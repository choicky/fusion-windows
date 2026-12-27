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
# Include the injected upgrade cases in this installer entry check.
& (Join-Path $PSScriptRoot 'upgrade.tests.ps1')
Write-Host 'PASS installer entry requires Windows PowerShell 5.1 (Desktop) and upgrade cases passed.'

# Prove that both elevated step-f actions are dominated by the opt-in and the
# explicit confirmation. Parse the walkthrough without loading or running it.
$walkthrough = Join-Path $PSScriptRoot '..\verify-wp4.ps1'
$ast = [System.Management.Automation.Language.Parser]::ParseFile(
  $walkthrough, [ref]$tokens, [ref]$errors)
if ($errors.Count -ne 0) { throw 'The walkthrough has parse errors.' }
$switch = @($ast.ParamBlock.Parameters | Where-Object { $_.Name.VariablePath.UserPath -eq 'RunRemoveUserDataStep' })
if ($switch.Count -ne 1 -or $switch[0].StaticType -ne [switch] -or $null -ne $switch[0].DefaultValue) {
  throw 'Step f must use an explicit switch with no default.'
}
$actions = @($ast.FindAll({
  param($node)
  $node -is [System.Management.Automation.Language.CommandAst] -and
    $node.GetCommandName() -eq 'Invoke-ElevatedScript' -and
    $node.Extent.Text -match '(RemoveUserData|reinstall-wp4\.2\.log)'
}, $true))
if ($actions.Count -ne 2) { throw 'Expected the two elevated step-f actions.' }
foreach ($action in $actions) {
  $guarded = $false
  for ($node = $action.Parent; $null -ne $node.Parent; $node = $node.Parent) {
    $guard = $node.Parent
    if ($guard -isnot [System.Management.Automation.Language.IfStatementAst]) { continue }
    $clause = $guard.Clauses[0]
    if ([object]::ReferenceEquals($node, $clause.Item2) -and
        $clause.Item1.Extent.Text -match '^\$RunRemoveUserDataStep -and \(Ask-YesNo ''.+%APPDATA%\\Fcitx5.+%LOCALAPPDATA%\\Fcitx5.+''\)$') {
      $guarded = $true
      break
    }
  }
  if (!$guarded) { throw 'A step-f action can run without the switch and confirmation.' }
}
Write-Host 'PASS step f requires an explicit opt-in and confirmation before both elevated actions.'
