# Tooling test for the R57 registration helpers in host-state.ps1.
#
# Scratch root only: every key created, read or deleted here lives under
# HKCU:\Software\FusionTest\<run-id>. The real CLSID key, HKLM and CTF\TIP are
# never touched, even when a check fails. The scratch root is removed in finally.
#
# There is no PowerShell test framework in this repository. This file follows the
# tooling scripts' own pattern (plain result objects, Write-Host lines and an exit
# code); the scripts' non-installing modes (-VerifyOnly, -DryRun, -Status and the
# unelevated refusal) remain the existing tooling tests.
#
# R57's cleanup helper (Remove-FusionStaleUserComOverride) was retired on
# 2026-12-06: the installer now only reads the per-user class and fails when it
# shadows the registration it wrote, because HKCU belongs to the account that has
# it. Sections 1 to 3 cover the read-only helpers that remain; section 4 asserts the
# retirement at source level, including that install.ps1 has no way to write a key.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File registration-state.tests.ps1

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
. (Join-Path $PSScriptRoot '..\host-state.ps1')

$identity = Get-FusionTsfIdentity
$runId = 'r57-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff') + '-' + [Guid]::NewGuid().ToString('N').Substring(0, 8)
$scratch = "HKCU:\Software\FusionTest\$runId"
$roots = Get-FusionRegistrationRoots -Base $scratch
$installedDll = Join-Path $scratch 'installed\FusionTsf.dll'
$foreignDll = Join-Path $scratch 'stage25\FusionTsf.dll'
$hostDiagnostics = Join-Path $PSScriptRoot '..\host-diagnostics.ps1'

$script:Failures = 0
function Assert-True {
  param([bool]$Condition, [string]$Message)
  if ($Condition) {
    Write-Host "PASS  $Message"
  } else {
    Write-Host "FAIL  $Message" -ForegroundColor Red
    $script:Failures++
  }
}
function Assert-Equal {
  param($Actual, $Expected, [string]$Message)
  Assert-True ($Actual -eq $Expected) ("{0} (expected '{1}', got '{2}')" -f $Message, $Expected, $Actual)
}
function Assert-Match {
  param([string]$Text, [string]$Pattern, [string]$Message)
  Assert-True ($Text -match $Pattern) $Message
}
function Set-ComRegistration([string]$ClassesRoot, [string]$Dll) {
  $key = Join-Path (Join-Path (Join-Path $ClassesRoot 'CLSID') $identity.Clsid) 'InprocServer32'
  New-Item -Path $key -Force | Out-Null
  Set-ItemProperty -LiteralPath $key -Name '(default)' -Value $Dll
}
function Remove-ComRegistration([string]$ClassesRoot) {
  $key = Join-Path (Join-Path $ClassesRoot 'CLSID') $identity.Clsid
  if (Test-Path -LiteralPath $key) { Remove-Item -LiteralPath $key -Recurse -Force }
}
function Get-StatusText {
  return ((& powershell.exe -NoProfile -ExecutionPolicy Bypass -File $hostDiagnostics `
        -Status -RegistrationRoot $scratch 2>&1) | Out-String)
}

if ($roots.HkcuClasses -eq 'HKCU:\SOFTWARE\Classes') {
  throw 'refusing to run: the scratch root would be the real user classes root'
}

try {
  # The machine class always names the installed DLL; only the per-user class varies.
  Set-ComRegistration $roots.HklmClasses $installedDll
  $userClsidKey = Join-Path (Join-Path $roots.HkcuClasses 'CLSID') $identity.Clsid

  # --- 1. no per-user key: nothing to report --------------------------------
  Remove-ComRegistration $roots.HkcuClasses
  $effective = Get-FusionEffectiveDll -Roots $roots
  Assert-Equal $effective.HkcuKey $false 'no HKCU key: HkcuKey is false'
  Assert-Equal $effective.EffectiveDll $installedDll 'no HKCU key: effective DLL is the machine DLL'
  Assert-Equal $effective.Source 'HKLM' 'no HKCU key: source is HKLM'
  Assert-Equal (Test-FusionStaleUserComOverride -Effective $effective) $false 'no HKCU key: not stale'
  $status = Get-StatusText
  Assert-Match $status 'HKCU DLL: none' '-Status (no key): HKCU is none'
  Assert-Match $status ([regex]::Escape($installedDll)) '-Status (no key): effective is the machine DLL'
  Assert-True ($status -notmatch 'WARNING') '-Status (no key): no warning'

  # --- 2. per-user key equal to the machine DLL: not stale ------------------
  Set-ComRegistration $roots.HkcuClasses $installedDll
  $effective = Get-FusionEffectiveDll -Roots $roots
  Assert-Equal $effective.HkcuDll $installedDll 'equal key: effective returns the HKCU value'
  Assert-Equal $effective.EffectiveDll $installedDll 'equal key: effective DLL is that value'
  Assert-Equal $effective.Source 'HKCU' 'equal key: HKCU supplies it'
  Assert-Equal (Test-FusionStaleUserComOverride -Effective $effective) $false 'equal key: not stale'
  $status = Get-StatusText
  Assert-Match $status ([regex]::Escape($installedDll)) '-Status (equal): HKCU is the installed DLL'
  Assert-True ($status -notmatch 'WARNING') '-Status (equal): no warning'
  Assert-Equal (Test-Path -LiteralPath $userClsidKey) $true 'equal key: the read-only helpers left the key alone'

  # --- 3. per-user key pointing elsewhere: stale, reported, untouched -------
  Set-ComRegistration $roots.HkcuClasses $foreignDll
  $effective = Get-FusionEffectiveDll -Roots $roots
  Assert-Equal $effective.HkcuDll $foreignDll 'foreign key: effective returns the HKCU value'
  Assert-Equal $effective.EffectiveDll $foreignDll 'foreign key: effective DLL is the per-user DLL'
  Assert-Equal (Test-FusionStaleUserComOverride -Effective $effective) $true 'foreign key: stale'
  Assert-True (Test-FusionStaleUserComOverride -Roots $roots) 'foreign key: the roots-only form agrees'
  $status = Get-StatusText
  Assert-Match $status 'WARNING' '-Status (foreign): warning is printed'
  Assert-Match $status 'administrator cannot clean it up for this user' '-Status (foreign): warning says another account cannot do it'
  Assert-Match $status 'signed-in user has to back the key up and delete' '-Status (foreign): warning names the manual backup and delete'
  Assert-Match $status 'sign out and back in' '-Status (foreign): warning names the sign out and in'
  Assert-Match $status 'windows-daily-use\.md#1-install-upgrade-uninstall' '-Status (foreign): warning points at the guide'
  Assert-True ($status -notmatch 'reg\.exe') '-Status (foreign): the warning carries no registry command'
  Assert-True ($status -notmatch 're-run the installer') '-Status (foreign): the installer is not offered as the cleanup'
  Assert-Equal (Test-Path -LiteralPath $userClsidKey) $true '-Status (foreign): reading the status removed nothing'
  Assert-Equal (Test-Path -LiteralPath (Join-Path (Join-Path $roots.HklmClasses 'CLSID') $identity.Clsid)) $true 'foreign key: the machine key is untouched'

  # --- 4. the retired cleanup is really gone --------------------------------
  Assert-True ($null -eq (Get-Command Remove-FusionStaleUserComOverride -ErrorAction SilentlyContinue)) 'retired: host-state.ps1 no longer defines the removal helper'
  $scripts = @('install.ps1', 'uninstall.ps1', 'host-state.ps1', 'host-diagnostics.ps1',
    'verify-wp4.ps1', 'walkthrough-assertions.ps1')
  $packageDir = Split-Path -Parent $PSScriptRoot
  $mentions = @($scripts | Where-Object {
      (Get-Content -LiteralPath (Join-Path $packageDir $_) -Raw) -match 'Remove-FusionStaleUserComOverride'
    })
  Assert-Equal $mentions.Count 0 ('retired: no packaging script mentions the helper' + $(if ($mentions.Count) { ": $($mentions -join ', ')" } else { '' }))
  # install.ps1 must have no way to write a registry key. A plain per-line text scan cannot
  # prove that: `New-Item -Force -Path $key` evades an adjacent `-Path` pattern and
  # `Remove-Item -LiteralPath $p` evades a path-text pattern when $p holds a registry path.
  # So the item-writing commands are taken from the script's own syntax tree, independent of
  # argument order, and matched against the only sites allowed to exist: three directory
  # creates (transcript parent, version directory, Start-Menu shortcut directory) and one
  # rollback Remove-Item of a DirectoryInfo.FullName. A registry-capable cmdlet, a New-Item
  # that is not a directory create, or any registry-shaped token in one of these invocations
  # fails here. This is a source-level check: running the real installer is out of scope for
  # a tooling test.
  $installPath = Join-Path $packageDir 'install.ps1'
  $toolText = Get-Content -LiteralPath $installPath -Raw
  $installTokens = $null
  $installErrors = $null
  $installAst = [System.Management.Automation.Language.Parser]::ParseFile(
    $installPath, [ref]$installTokens, [ref]$installErrors)
  Assert-Equal @($installErrors).Count 0 'install.ps1 parses without syntax errors'
  $registryShape = 'HKCU|HKLM|HKEY_|Classes|CLSID|Software\\|CTF'
  $allowedCreates = 3
  $allowedDeletes = 1
  $creates = @()
  $deletes = @()
  $otherWrites = @()
  if ($installAst) {
    $writeCmdlets = @('Set-Item', 'Set-ItemProperty', 'New-Item', 'New-ItemProperty', 'Remove-Item',
      'Remove-ItemProperty', 'Clear-Item', 'Clear-ItemProperty')
    $commands = @($installAst.FindAll({
        param($node)
        $node -is [System.Management.Automation.Language.CommandAst] -and
        ($writeCmdlets -contains $node.GetCommandName())
      }, $true))
    foreach ($command in $commands) {
      $name = $command.GetCommandName()
      $text = $command.Extent.Text
      if ($name -eq 'New-Item') { $creates += @{ Text = $text; Command = $command } }
      elseif ($name -eq 'Remove-Item') { $deletes += @{ Text = $text; Command = $command } }
      else { $otherWrites += ("{0} at line {1}: {2}" -f $name, $command.Extent.StartLineNumber, $text) }
    }
  }
  Assert-Equal $otherWrites.Count 0 ('install.ps1 uses no property-setting or clearing item cmdlet' +
    $(if ($otherWrites.Count) { ":`n  " + ($otherWrites -join "`n  ") } else { '' }))
  Assert-Equal $creates.Count $allowedCreates ('install.ps1 creates exactly the ' + $allowedCreates +
    ' known directories, no key' + $(if ($creates.Count -ne $allowedCreates) {
      ":`n  " + (($creates | ForEach-Object { $_.Text }) -join "`n  ") } else { '' }))
  Assert-Equal $deletes.Count $allowedDeletes ('install.ps1 deletes exactly the ' + $allowedDeletes +
    ' known directory tree, no key' + $(if ($deletes.Count -ne $allowedDeletes) {
      ":`n  " + (($deletes | ForEach-Object { $_.Text }) -join "`n  ") } else { '' }))
  $nonDirectory = @($creates | Where-Object { $_.Text -notmatch '-ItemType\s+Directory' } |
    ForEach-Object { "line $($_.Command.Extent.StartLineNumber): $($_.Text)" })
  Assert-Equal $nonDirectory.Count 0 ('every New-Item is a directory create' +
    $(if ($nonDirectory.Count) { ":`n  " + ($nonDirectory -join "`n  ") } else { '' }))
  $registryTargets = @(($creates + $deletes) | Where-Object { $_.Text -match $registryShape } |
    ForEach-Object { "line $($_.Command.Extent.StartLineNumber): $($_.Text)" })
  Assert-Equal $registryTargets.Count 0 ('no item write names a registry path' +
    $(if ($registryTargets.Count) { ":`n  " + ($registryTargets -join "`n  ") } else { '' }))
  # The one delete site reaches its target through a loop variable, so its own text says
  # nothing about what it removes. Read the target out of the syntax tree: it must be exactly
  # one argument, of the form <variable>.FullName, with no additional target expression after
  # it, and that variable must be bound to the installed-versions enumeration under Program
  # Files. `-LiteralPath $directory.FullName, $p` therefore fails, as does a positional or
  # renamed second path argument.
  $unbound = @()
  $pathParameterNames = @('LiteralPath', 'Path')
  $valueParameters = '^(ErrorAction|WarningAction|InformationAction|ProgressAction|OutBuffer|PipelineVariable|ErrorVariable|WarningVariable|InformationVariable)$'
  foreach ($delete in $deletes) {
    $site = ("line {0}: {1}" -f $delete.Command.Extent.StartLineNumber, $delete.Text)
    $elements = @($delete.Command.CommandElements)
    $parameter = @($elements | Where-Object {
        $_ -is [System.Management.Automation.Language.CommandParameterAst] -and
        $pathParameterNames -contains $_.ParameterName
      })
    if ($parameter.Count -ne 1) { $unbound += ($site + ' (path parameters: ' + $parameter.Count + ')'); continue }
    $index = [Array]::IndexOf($elements, $parameter[0])
    $target = $null
    if ($index + 1 -lt $elements.Count) { $target = $elements[$index + 1] }
    if ($target -isnot [System.Management.Automation.Language.MemberExpressionAst] -or
        $target.Member.Extent.Text -ne 'FullName' -or
        $target.Expression -isnot [System.Management.Automation.Language.VariableExpressionAst]) {
      $unbound += ($site + ' (the target is not exactly one <variable>.FullName)'); continue
    }
    $stray = @()
    for ($k = $index + 2; $k -lt $elements.Count; $k++) {
      $element = $elements[$k]
      if ($element -is [System.Management.Automation.Language.CommandParameterAst]) { continue }
      $previous = $elements[$k - 1]
      $isValueOfKnownParameter = ($previous -is [System.Management.Automation.Language.CommandParameterAst] -and
        $previous.ParameterName -match $valueParameters)
      if (-not $isValueOfKnownParameter) { $stray += $element.Extent.Text }
    }
    if ($stray.Count) { $unbound += ($site + ' (additional target expressions: ' + ($stray -join ', ') + ')'); continue }
    $name = $target.Expression.VariablePath.UserPath
    $loop = @($toolText -split "`r?`n" | Where-Object { $_ -match ('foreach\s+\(\$' + $name + '\s+in\s+@\(') })
    if ($loop.Count -ne 1 -or $loop[0] -notmatch 'Get-ChildItem\s+-LiteralPath\s+\$installRoot\s+-Directory') {
      $unbound += ($site + ': $' + $name + ' is not bound to the installed-versions enumeration (' + ($loop -join ' | ') + ')')
    }
  }
  Assert-Equal $unbound.Count 0 ('every Remove-Item names exactly one version directory' +
    $(if ($unbound.Count) { ":`n  " + ($unbound -join "`n  ") } else { '' }))
  Assert-True ($toolText -match "\[Environment\]::GetFolderPath\('ProgramFiles'\)") 'the delete root comes from Program Files, not a registry hive'

  # The remaining ways to touch the registry are not order-dependent, so text suffices.
  $escapeHatches = @('reg\.exe', 'regedit', 'Microsoft\.Win32\.Registry', 'RegistryKey',
    '\[Registry\]::', 'Set-WinUserLanguageList')
  $escapes = @($escapeHatches | Where-Object { $toolText -match $_ })
  Assert-Equal $escapes.Count 0 ('install.ps1 contains no registry tool, .NET registry API or ' +
    'user-language-list call' + $(if ($escapes.Count) { ": $($escapes -join ', ')" } else { '' }))
  # The kept failure path still reads the effective DLL and points at the guide.
  $installText = Get-Content -LiteralPath (Join-Path $packageDir 'install.ps1') -Raw
  Assert-True ($installText -match 'Get-FusionEffectiveDll') 'install.ps1 still checks the effective DLL'
  Assert-True ($installText -match 'windows-daily-use\.md#1-install-upgrade-uninstall') 'install.ps1 failure names the guide'
} finally {
  if (Test-Path -LiteralPath $scratch) { Remove-Item -LiteralPath $scratch -Recurse -Force -ErrorAction SilentlyContinue }
}

Write-Host ''
if ($script:Failures -eq 0) {
  Write-Host 'registration-state: PASS'
  exit 0
} else {
  Write-Host ("registration-state: FAIL ({0} check(s))" -f $script:Failures) -ForegroundColor Red
  exit 1
}
