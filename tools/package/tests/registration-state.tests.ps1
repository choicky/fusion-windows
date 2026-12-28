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
  # R89. Inspect the parsed installer without creating or querying a task.
  $taskSettings = @($installAst.FindAll({
    param($node)
    $node -is [System.Management.Automation.Language.AssignmentStatementAst] -and
      $node.Right.Extent.Text -match '^New-ScheduledTaskSettingsSet\b'
  }, $true))
  $hostSettings = ($taskSettings | Where-Object { $_.Left.Extent.Text -eq '$settings' }).Right.Extent.Text
  $traySettings = ($taskSettings | Where-Object { $_.Left.Extent.Text -eq '$traySettings' }).Right.Extent.Text
  Assert-True ($toolText -match '(?m)^\s*\$hostPriority\s*=\s*[456]\s*$' -and
    $hostSettings -match '-Priority\s+\$hostPriority\b' -and
    $toolText -match '(?s)Register-ScheduledTask -TaskName \$taskName\b.*?-Settings \$settings\b') 'Host registers an explicit normal priority'
  Assert-True ($traySettings -notmatch '-Priority\b') 'tray keeps scheduler priority'
  Assert-True ($toolText -match 'priority=\$\(\$task.Priority\)' -and
    $toolText -match 'if\s*\(\$task.Priority -ne \$hostPriority\)\s*\{\s*throw') 'installer prints and rejects mismatched Host priority'
  Assert-True ((Get-Content -LiteralPath (Join-Path $packageDir 'host-state.ps1') -Raw) -match
    '(?m)^\s*Priority\s*=\s*\$task.Settings.Priority\s*$') 'read-back includes the registered priority'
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
  # R76 fixtures have independent identities. No real language, override or TSF calls.
  $pair = '{8B7C4A90-5E2D-4B1F-9A31-6C0F42D1E7A4}{D4A1F6B2-3C58-4E77-8A90-1B5D9C06E4F1}'
  Assert-Equal ($identity.Clsid + $identity.Profile) $pair 'PowerShell pair matches native GUID fixture'
  Assert-True ($toolText -notmatch 'Get-WinUserLanguageList|Set-WinDefaultInputMethodOverride') 'install has no list or default call'
  $legacy = "0409:$pair"
  $zh = "0804:$pair"
  $other = $pair.Replace('D4A1','D5A1')
  $foreign = $pair.Replace('8B7C','AB7C')
  foreach ($bad in @("x$zh","$zh!",("0804:"+$other),("0804:"+$foreign),'0409:00000409',"804:$pair","$zh`n")) {
    Assert-True ($null -eq (Get-FusionTokenLanguage $bad)) 'reject non-exact token'
  }
  Assert-Equal (Get-FusionTokenLanguage $legacy.ToLowerInvariant()) '0409' 'case-independent token'
  $script:listWrites = 0
  $script:mockList = [Collections.Generic.List[object]]::new()
  $script:mockList.Add([pscustomobject]@{
      LanguageTag='zh-Hans-CN'; InputMethodTips=[Collections.Generic.List[string]]::new()
      Handwriting=$true
    })
  $tips = $script:mockList[0].InputMethodTips
  $tips.Add('0409:00000409')
  $tips.Add("0804:$other")
  function Get-WinUserLanguageList { if ($script:badList) { throw 'fixture' }; return ,$script:mockList }
  function Set-WinUserLanguageList { param($LanguageList,[switch]$Force)
    $script:written = $LanguageList
    ++$script:listWrites
  }
  function Test-FusionSessionUser { $script:sameUser }
  function Get-FusionStoredOverride { if ($script:badSetting) { throw 'fixture' }; $script:stored }
  function Get-WinDefaultInputMethodOverride {
    if ($script:commandError) { throw 'fixture -2147467259' }
    if ($script:reported) { [pscustomobject]@{ InputMethodTip=$script:reported } }
  }
  $script:commandError = $true
  $script:sameUser = $true
  $script:stored = $null
  $script:badList = $script:badSetting = $false
  $script:failRemoval = $false
  $script:attempts = @()
  $machine = Join-Path $roots.HklmTip $identity.Clsid
  $user = Join-Path $roots.HkcuTip $identity.Clsid
  function Add-TestPair($Tree,$Code,$Name=$identity.Profile) {
    $path = "$Tree\LanguageProfile\0x0000$Code\$Name"
    $null = New-Item $path -Force
    $null = New-ItemProperty -LiteralPath $path -Name Enable -Value 1 -PropertyType DWord -Force
  }
  function Invoke-FusionProfileRemoval($Dll,$Codes) {
    $script:attempts += ($Codes -join ',')
    if ($script:failRemoval) { return 7 }
    foreach ($code in $Codes) {
      $path = "$machine\LanguageProfile\0x0000$code\$($identity.Profile)"
      if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Force }
    }
    return 0 # leave the user enablement behind
  }
  function Invoke-Fixture {
    @(Invoke-FusionRegistrationCleanup 'X:\new.dll' 'X:\new.dll' $roots) -join ' '
  }
  function Read-Unrelated {
    $values = foreach ($tree in $machine,$user) {
      foreach ($key in Get-ChildItem -LiteralPath $tree -Recurse) {
        if ($key.PSChildName -ne $identity.Profile -or $key.Name -match '0x00000804') {
          "$($key.Name)=$($key.GetValue('Enable'))"
        }
      }
    }
    ($values -join ';') + ($script:mockList | ConvertTo-Json -Depth 5 -Compress)
  }
  foreach ($tree in $machine,$user) {
    Add-TestPair $tree '0804'
    Add-TestPair $tree '0409'
    Add-TestPair $tree '0409' $other.Substring(38)
  }
  $initial = Read-Unrelated
  $script:reported = $null
  $script:commandError = $false
  Assert-Equal (Get-FusionOverrideState) Absent 'both readers report no override'
  $script:commandError = $true
  $script:stored = $null
  Assert-Equal (Get-FusionOverrideState) Absent 'positive stored absence despite command failure'
  $enableKey = "$user\LanguageProfile\0x00000804\$($identity.Profile)"
  Set-ItemProperty -LiteralPath $enableKey -Name Enable -Value 0
  Assert-Match (Invoke-Fixture) '启用' 'disabled 0804 blocks migration'
  Set-ItemProperty -LiteralPath $enableKey -Name Enable -Value 1
  $machineKey = "$machine\LanguageProfile\0x00000804\$($identity.Profile)"
  Remove-Item -LiteralPath $machineKey -Force
  Assert-Match (Invoke-Fixture) '已注册' 'unregistered 0804 blocks migration'
  Add-TestPair $machine '0804'
  $script:mockList[0].LanguageTag = 'zh-Hans-CN'
  $script:badSetting = $true
  Assert-Match (Invoke-Fixture) '默认输入法' '7700 unknown override gives guidance'
  Assert-Equal $script:attempts.Count 0 '7700 unknown override retains 0409'
  $script:badSetting = $false
  $script:commandError = $false
  $script:reported = $legacy
  Assert-Equal (Get-FusionOverrideState) Unknown 'command and stored setting disagree'
  $script:commandError = $true
  foreach ($value in $legacy,$zh,'0409:00000409',"$legacy!") {
    $script:stored = $value
    $expect = if ($value -eq $legacy) {'LegacyFusion'} elseif ($value -eq $zh) {'ChineseFusion'} elseif ($value -like '*!') {'Unknown'} else {'Other'}
    Assert-Equal (Get-FusionOverrideState) $expect 'stored override classification despite command error'
  }
  $script:stored = $legacy
  Assert-Match (Invoke-Fixture) '高级键盘设置' 'legacy default preserved with guidance'
  $script:stored = $null
  $script:badList = $true
  Assert-Match (Invoke-Fixture) '语言列表' 'unreadable list'
  $script:badList = $false
  foreach ($script:sameUser in $false,$null) {
    Assert-Match (Invoke-Fixture) '账户' 'different or unknown session user'
  }
  $script:sameUser = $true
  $script:mockList[0].LanguageTag = 'zh-Hant-TW'
  Assert-Match (Invoke-Fixture) 'Win\+Space' 'no Simplified Chinese'
  $script:mockList[0].LanguageTag = 'zh-Hans-CN'
  foreach ($case in 'dll','machine','enable','account','list','override') {
    foreach ($unknown in $false,$true) {
      $stores = Get-FusionProfileStores $roots
      $languages = Get-FusionLanguageState
      $default = 'Absent'
      $same = $true
      $dll = 'X:\new.dll'
      switch ($case) {
        dll { $dll = if ($unknown) { $null } else { 'X:\other.dll' } }
        machine { if ($unknown) { $stores.Machine.Status='Unreadable' } else { $stores.Machine.Languages = @() } }
        enable { if ($unknown) { $stores.User.Status='Unreadable' } else { $stores.User.Languages = @() } }
        account { $same = if ($unknown) { $null } else { $false } }
        list { $languages.Chinese = if ($unknown) { $null } else { $false } }
        override { $default = if ($unknown) { 'Unknown' } else { 'LegacyFusion' } }
      }
      $blocked = @(Get-FusionCleanupBlockers $stores $languages $default $same $dll 'X:\new.dll')
      Assert-True ($blocked.Count -gt 0) "guard blocks $case unknown=$unknown"
    }
  }
  Assert-Equal (Read-Unrelated) $initial 'blocked runs preserve all unrelated entries'
  Assert-Equal $script:attempts.Count 0 'all guard failures perform no removal'
  Assert-Equal (Invoke-Fixture) '' '7700 confirmed absent override: silent success'
  Assert-Equal ($script:attempts -join ';') '0409' '7700 removes exactly English'
  Assert-Equal @(Get-FusionExtras (Get-FusionProfileStores $roots)).Count 0 'surviving user enablement deleted'
  Assert-Equal (Read-Unrelated) $initial 'other profiles and list unchanged'
  Assert-Equal (Invoke-Fixture) '' 'second run silent'
  Assert-Equal $script:attempts.Count 1 'repeat run zero writes'
  $script:badSetting = $true
  Assert-Equal (Invoke-Fixture) '' 'no extras: unreadable override needs no guidance'
  $script:badSetting = $false
  $script:stored = $legacy
  Assert-Equal (Invoke-Fixture) '' 'no extras: legacy override needs no cleanup'
  $script:stored = $null
  $script:badList = $true
  Assert-Match (Invoke-Fixture) '语言列表' 'no extras: unreadable list still reported'
  $script:badList = $false
  $tips.Add($legacy)
  Assert-Match (Invoke-Fixture) '语言列表' 'no extras: legacy list token still reported'
  $null = $tips.Remove($legacy)
  $script:mockList[0].LanguageTag = 'en-US'
  Assert-Match (Invoke-Fixture) 'Win\+Space' 'fresh install without Chinese'
  $script:mockList[0].LanguageTag = 'zh-Hans-CN'
  Add-TestPair $machine '0409'
  Add-TestPair $user '0404'
  $script:failRemoval = $true
  Assert-Match (Invoke-Fixture) '未完成' 'partial failure reported without failing setup'
  Assert-Equal $script:attempts[1] '0404,0409' 'union of both stores after downgrade'
  $script:failRemoval = $false
  $tips.Add($legacy)
  Assert-Match (Invoke-Fixture) '语言列表' 'other Fusion tokens reported on upgrade'
  Assert-Equal $script:listWrites 0 'upgrade never writes list'
  $beforeTips = $tips -join ';'
  $tips.Add($zh.ToLowerInvariant())
  $tips.Add($zh)
  $null = Remove-FusionUserInputState -TipRoot $roots.HkcuTip
  Assert-Equal ($tips -join ';') $beforeTips 'uninstall removes only exact 0804 tokens'
  Assert-True (!(Test-Path -LiteralPath $user)) 'all user profiles removed'
  $null = Remove-FusionUserInputState -TipRoot $roots.HkcuTip
  Assert-Equal $script:listWrites 1 'no rewrite when 0804 absent'
  $script:stored = $zh
  $warnings = @(Get-FusionUninstallWarnings $roots) -join ' '
  Assert-Match $warnings 'Machine' 'machine survivor reported'
  Assert-Match $warnings '0409' 'other list token reported'
  Assert-Match $warnings 'Default override' 'Fusion override reported without changing'
  . (Join-Path $packageDir 'uninstall-cleanup.ps1')
  Remove-FusionUninstallRegistrationKeys -Keys @($machine)
  Assert-Equal (Get-FusionProfileStores $roots).Machine.Status 'Absent' 'machine tree removed without loaded English'

  # Windows PowerShell emits the entire typed list as one pipeline object.
  $original = $script:mockList
  foreach ($case in 'zh-CN','zh-Hans-CN,en-US','en-US,zh-Hans-CN','en-US,zh-Hant-TW','','error') {
    $script:mockList = [Collections.Generic.List[object]]::new()
    $script:badList = $case -eq 'error'
    $tags = @($case -split ',' | Where-Object { $_ -and !$script:badList })
    foreach ($tag in $tags) {
      $entries = [Collections.Specialized.StringCollection]::new()
      $entries.AddRange([string[]]@($legacy,"$zh!"))
      $script:mockList.Add([pscustomobject]@{LanguageTag=$tag; InputMethodTips=$entries})
    }
    $before = ConvertTo-Json -InputObject $script:mockList -Depth 5 -Compress
    $hasChinese = $tags -contains 'zh-CN' -or $tags -contains 'zh-Hans-CN'
    if ($hasChinese) {
      foreach ($item in $script:mockList) {
        if ($item.LanguageTag -ne 'en-US') { [void]$item.InputMethodTips.Add($zh) }
      }
    }
    $script:written = $null
    $script:listWrites = 0
    $state = (Get-FusionUserInputState $roots.HkcuTip).LanguageList
    $status = if ($script:badList) { 'Unreadable' } elseif ($tags.Count) { 'Present' } else { 'Absent' }
    Assert-Equal $state.Status $status "list status [$case]"
    Assert-True (($script:badList -and $null -eq $state.Chinese) -or
      (!$script:badList -and $hasChinese -eq $state.Chinese)) "Chinese detection [$case]"
    $rows = $state.PSObject.Properties['Languages']
    Assert-True ($null -ne $rows -and $rows.Value.Count -eq $tags.Count -and
      (@(foreach ($row in $rows.Value) { $row.LanguageTag }) -join ',') -eq ($tags -join ',') -and
      @(foreach ($row in $rows.Value) {
        if (($row.Tips -join ';') -ne ($script:mockList[$tags.IndexOf($row.LanguageTag)].InputMethodTips -join ';')) { 1 }
      }).Count -eq 0) "snapshot languages and tips [$case]"
    $removed = Remove-FusionUserInputState -TipRoot $roots.HkcuTip
    Assert-True ($script:listWrites -eq [int]$hasChinese -and $removed.LanguageTipRemoved -eq $hasChinese -and
      [bool]$removed.Warning -eq $script:badList -and (!$hasChinese -or
        [object]::ReferenceEquals($script:written,$script:mockList))) "write original list only on removal [$case]"
    Assert-Equal (ConvertTo-Json -InputObject $script:mockList -Depth 5 -Compress) $before "preserve list [$case]"
  }
  $script:badList = $false
  $script:mockList = $original
  # Exercise only the registration function from the parsed installer.
  # Substitute both regsvr32 calls. The two scratch stores must stay distinct.
  $setup = $installAst.Find({
    param($node)
    $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and
      $node.Name -eq 'Install-FusionTipClasses'
  }, $false)
  . ([scriptblock]::Create($setup.Extent.Text))
  function Write-Step($message) {}
  $pairRoot = "$scratch\pair"
  $dir = Join-Path $env:TEMP $runId
  $dir32 = Join-Path $dir 'bin32\FusionTsf.dll'
  $dir64 = Join-Path $dir 'bin\FusionTsf.dll'
  $views = @{}
  foreach ($arch in 'x86','x64') {
    $views[$arch] = Get-FusionRegistrationRoots -Base $pairRoot -Arch $arch
    if (!$views[$arch].HklmClasses.StartsWith($pairRoot + '\') -or
        !$views[$arch].HkcuClasses.StartsWith($pairRoot + '\')) { throw 'Unsafe fixture' }
  }
  $script:calls = @()
  $script:failAt = ''
  function Invoke-PackageScript($ScriptPath, $Parameters) {
    $arch = $Parameters.Arch
    $script:calls += $arch
    if ($arch -eq $script:failAt) { return @{Ok=$false; Error='fixture'} }
    if ((Split-Path -Leaf $ScriptPath) -eq 'register.ps1') {
      Set-ComRegistration $views[$arch].HklmClasses $Parameters.DllPath
    } elseif ((Split-Path -Leaf $ScriptPath) -eq 'unregister.ps1') {
      Remove-ComRegistration $views[$arch].HklmClasses
    } else { throw 'Unexpected helper' }
    return @{Ok=$true}
  }
  function Test-Pair {
    (Get-FusionRegisteredDll $views.x86) -eq $dir32 -and (Get-FusionRegisteredDll $views.x64) -eq $dir64
  }
  function Assert-StepFailure($Expected) {
    $failed = $false
    try { Install-FusionTipClasses $dir $pairRoot }
    catch { if ($_.Exception.Message -notlike "$Expected failed*") { throw }; $failed = $true }
    Assert-True ($failed -and $script:currentStep -eq $Expected) "named failure $Expected"
  }
  try {
    Install-FusionTipClasses $dir $pairRoot
    Assert-True ((Test-Pair) -and ($script:calls -join ',') -eq 'x86,x64') 'fresh install in order'
    Install-FusionTipClasses $dir $pairRoot
    Assert-True ((Test-Pair) -and ($script:calls -join ',') -eq 'x86,x64,x86,x64') 'repeat repairs both'
    Remove-ComRegistration $views.x86.HklmClasses
    Set-ComRegistration $views.x64.HklmClasses "$dir\old\bin\FusionTsf.dll"
    Install-FusionTipClasses $dir $pairRoot
    Assert-True (Test-Pair) 'upgrade x64-only version'
    $null = New-Item -ItemType File $dir32,$dir64 -Force
    $script:calls = @()
    $owned = Remove-FusionTipClasses $dir $pairRoot
    Assert-True ($owned -and ($script:calls -join ',') -eq 'x86,x64' -and
      !(Get-FusionRegisteredDll $views.x86) -and !(Get-FusionRegisteredDll $views.x64)) 'complete removal in order'

    $script:failAt = 'x64'
    Assert-StepFailure 'register-x64'
    Assert-True ((Get-FusionRegisteredDll $views.x86) -eq $dir32 -and
      !(Get-FusionRegisteredDll $views.x64)) 'first class survives second failure'
    $script:failAt = ''
    Install-FusionTipClasses $dir $pairRoot
    Assert-True (Test-Pair) 'repeat repairs interrupted install'
    foreach ($arch in 'x86','x64') {
      Set-ComRegistration $views[$arch].HkcuClasses $foreignDll
      Assert-StepFailure "registration-check-$arch"
      $view = Get-FusionRegistrationStatus $views[$arch]
      Assert-True ($view.Stale -and $view.HkcuDll -eq $foreignDll) "status shows $arch override"
      Remove-ComRegistration $views[$arch].HkcuClasses
    }
    Remove-Item -LiteralPath $dir32,$dir64
    Set-ComRegistration $views.x86.HkcuClasses $foreignDll
    Set-ComRegistration $views.x64.HkcuClasses $foreignDll
    $owned = Remove-FusionTipClasses $dir $pairRoot
    Assert-True ($owned -and !(Get-FusionRegisteredDll $views.x86) -and
      !(Get-FusionRegisteredDll $views.x64)) 'missing DLLs leave neither class'
    Assert-True ((Get-FusionEffectiveDll $views.x86).HkcuDll -eq $foreignDll -and
      (Get-FusionEffectiveDll $views.x64).HkcuDll -eq $foreignDll) 'both user classes preserved'
    Set-ComRegistration $views.x86.HklmClasses $dir32
    Set-ComRegistration $views.x64.HklmClasses "$dir-other\bin\FusionTsf.dll"
    $owned = Remove-FusionTipClasses $dir $pairRoot
    Assert-True (!$owned -and !(Get-FusionRegisteredDll $views.x86) -and
      (Get-FusionRegisteredDll $views.x64) -eq "$dir-other\bin\FusionTsf.dll") 'partial uninstall preserves foreign registration'

    foreach ($arch in 'x86','x64') {
      Remove-ComRegistration $views[$arch].HkcuClasses
      $null = New-Item -Path (Join-Path $views[$arch].HkcuClasses "CLSID\$($identity.Clsid)") -Force
    }
    Install-FusionTipClasses $dir $pairRoot
    . (Join-Path $packageDir 'walkthrough-assertions.ps1')
    Assert-True ((Test-RegistrationPointsTo $dir32 x86 $pairRoot).Ok -and
      (Test-RegistrationPointsTo $dir64 x64 $pairRoot).Ok) 'walkthrough checks each view without a bare CLSID override'
    $snapshot = Get-FusionRegistrationSnapshot $pairRoot | ConvertTo-Json -Depth 6 | ConvertFrom-Json
    foreach ($arch in 'x86','x64') {
      $entry = $snapshot.Registration.$arch | Where-Object Hive -eq HKCU
      Assert-True ($entry.ClassKey -and !$entry.ComKey -and $snapshot.DllSource.$arch -eq 'HKLM') "$arch bare user CLSID visible without shadowing"
    }
    Assert-True ($snapshot.EffectiveDll.x86 -eq $dir32 -and $snapshot.EffectiveDll.x64 -eq $dir64) 'named snapshot resolves each view'

    # Inject at the final deletion, after ownership has been established.
    # Both DLL files are absent, so the real fallback runs on each retry.
    $script:deleteClass = (Get-Command Remove-FusionMachineClass).ScriptBlock
    $script:deleteShared = (Get-Command Remove-FusionUninstallRegistrationKeys).ScriptBlock
    function Remove-FusionMachineClass($Roots,$Arch,$Dll) {
      if ($script:fault -eq $Arch) { throw 'injected' }
      & $script:deleteClass $Roots $Arch $Dll
    }
    function Remove-FusionUninstallRegistrationKeys($Keys) {
      if ($script:fault -eq 'shared TIP') { throw 'injected' }
      & $script:deleteShared -Keys $Keys
    }
    $shared = Join-Path $views.x64.HklmTip $identity.Clsid
    $personal = Join-Path $views.x64.HkcuTip $identity.Clsid
    $script:sameUser = $true
    foreach ($failure in 'x86','x64','shared TIP') {
      Install-FusionTipClasses $dir $pairRoot
      $null = New-Item -Path $shared,$personal -Force
      $tips.Add($zh)
      $script:fault = $failure
      $warnings = @(Remove-FusionTipRegistration $dir $pairRoot 3>&1) -join ' '
      Assert-True ($warnings.Contains("Incomplete removal ($failure)") -and
        [bool](Get-FusionClass $views.x86.HklmClasses x86) -eq ($failure -eq 'x86') -and
        [bool](Get-FusionClass $views.x64.HklmClasses x64) -eq ($failure -eq 'x64') -and
        (Test-Path $shared) -eq ($failure -eq 'shared TIP') -and
        !(Test-Path $personal) -and $tips -notcontains $zh) "$failure warning preserves independent cleanup"
      $script:fault = ''
      Remove-FusionTipRegistration $dir $pairRoot
      Assert-True (!(Get-FusionClass $views.x86.HklmClasses x86) -and
        !(Get-FusionClass $views.x64.HklmClasses x64) -and !(Test-Path $shared) -and
        !(Test-Path $personal) -and $tips -notcontains $zh) "$failure repaired by second run"
    }
    $null = New-Item -Path $shared,$personal -Force
    $tips.Add($zh)
    Set-ComRegistration $views.x64.HklmClasses "$dir-other\bin\FusionTsf.dll"
    Remove-FusionTipRegistration $dir $pairRoot
    Assert-True ((Get-FusionRegisteredDll $views.x64) -eq "$dir-other\bin\FusionTsf.dll" -and
      (Test-Path $shared) -and (Test-Path $personal) -and $tips -contains $zh) 'foreign x64 class and all shared and user state preserved'
  } finally {
    if (Test-Path -LiteralPath $dir) { Remove-Item -LiteralPath $dir -Recurse -Force }
  }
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
