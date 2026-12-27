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

. (Join-Path $PSScriptRoot '..\host-state.ps1')
# Use real shortcuts in private folders, including a path outside code page 936.
$shell = New-Object -ComObject WScript.Shell
$version = (New-Item -ItemType Directory -Path (Join-Path $env:TEMP ([guid]::NewGuid().ToString()))).FullName
$unicodeMenu = (New-Item -ItemType Directory -Path (Join-Path $env:TEMP ("menu-🦉-" + [guid]::NewGuid()))).FullName
$paths = Get-FusionShortcuts $unicodeMenu
foreach ($target in "$env:SystemRoot\System32\notepad.exe","$env:SystemRoot\System32\cmd.exe") {
  foreach ($path in $paths.Settings,$paths.Restart) {
    $arguments = if ($path -eq $paths.Restart) { '-NoProfile -File "test path"' } else { '' }
    Save-FusionShortcut $shell $path $version $target $arguments 'fixture'
    # The shell reader also needs an ANSI path.
    $copy = Join-Path $version 'read.lnk'
    [IO.File]::Copy($path, $copy)
    $link = $shell.CreateShortcut($copy)
    if ($link.TargetPath -ne $target -or $link.Arguments -ne $arguments -or
        $link.WorkingDirectory -ne $version -or $link.Description -ne 'fixture') { throw 'Wrong shortcut' }
    [IO.File]::Delete($copy)
  }
  if (@(Get-ChildItem -Force $version).Count -or @(Get-ChildItem -Force $unicodeMenu).Count -ne 2) {
    throw 'Unexpected shortcut residue'
  }
  Write-Host "PASS real Unicode links and arguments for $target"
}
$failed = $false
try { Save-FusionShortcut $shell $unicodeMenu $version $target '' 'fixture' } catch { $failed = $true }
if (!$failed -or @(Get-ChildItem -Force $version).Count) { throw 'Expected clean failure' }
Write-Host 'PASS failed shortcut move leaves no temporary files'

$menu = New-Item -ItemType Directory -Path (Join-Path $env:TEMP ([guid]::NewGuid().ToString()))
$links = Get-FusionShortcuts $menu.FullName
function Assert-Menu([string[]]$Expected) {
  $names = @(Get-ChildItem -LiteralPath $menu.FullName -Name | Sort-Object)
  if (($names -join '|') -cne (($Expected | Sort-Object) -join '|')) { throw 'Unexpected shortcut set' }
}
$foreign = 'Other.lnk'
$legacy = @('Fusion Settings.lnk', 'Restart FusionHost.lnk')
$current = @('Fusion 设置.lnk', '重启输入法后台.lnk')
Set-Content -LiteralPath (Join-Path $menu.FullName $foreign) -Value 'fixture'
Set-Content -LiteralPath $links.Settings,$links.Restart -Value 'fixture'
Assert-Menu ($current + $foreign)
Write-Host 'PASS fresh shortcut names'
foreach ($name in $legacy) { Set-Content -LiteralPath (Join-Path $menu.FullName $name) -Value 'fixture' }
Remove-FusionShortcuts $menu.FullName -LegacyOnly
Assert-Menu ($current + $foreign)
Write-Host 'PASS upgrade removes only old names'
Remove-FusionShortcuts $menu.FullName
Assert-Menu @($foreign)
Write-Host 'PASS uninstall new names'
foreach ($name in $legacy) { Set-Content -LiteralPath (Join-Path $menu.FullName $name) -Value 'fixture' }
Remove-FusionShortcuts $menu.FullName
Assert-Menu @($foreign)
Write-Host 'PASS uninstall old names and preserve unrelated file'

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
