# R70 detector regression, run as a CTest test and therefore inside the R68 run root.
#
# It starts one test-owned helper process that loads a scratch DLL named
# FusionTsf.dll, reads the installer's shared read-only process/module detector,
# exercises the installer report writer, and stops only that helper.
# No Fusion registration, install, Host, owner profile or registry key is touched.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File stale-dll-notice.tests.ps1 `
#     -BuildDir <Release build dir> -SourceRoot <fusion-windows checkout>

param(
  [Parameter(Mandatory = $true)][string]$BuildDir,
  [Parameter(Mandatory = $true)][string]$SourceRoot,
  [int]$PointerSize = 8
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
$utf8 = New-Object System.Text.UTF8Encoding($false)
[Console]::OutputEncoding = $utf8
$OutputEncoding = $utf8
. (Join-Path $SourceRoot 'tools\package\host-state.ps1')

$script:Failures = 0
function Assert-True {
  param([bool]$Condition, [string]$Message)
  if ($Condition) {
    Write-Host "PASS  $Message"
  } else {
    Write-Host "FAIL  $Message" -ForegroundColor Red
    ++$script:Failures
  }
}
function Assert-Equal {
  param($Actual, $Expected, [string]$Message)
  Assert-True ($Actual -eq $Expected) ("{0} (expected '{1}', got '{2}')" -f $Message, $Expected, $Actual)
}
# Load only the installer's writer definition. The installer itself is never invoked.
$installer = Join-Path $SourceRoot 'tools\package\install.ps1'
$tokens = $null
$errors = $null
$ast = [System.Management.Automation.Language.Parser]::ParseFile($installer, [ref]$tokens, [ref]$errors)
if ($errors.Count) { throw ($errors -join [Environment]::NewLine) }
$writer = $ast.Find({
  param($node)
  $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Write-StaleTsfHolders'
}, $false)
. ([scriptblock]::Create($writer.Extent.Text))

# Pre-R70 step 9 broke after the first match for each process. It returned the
# same fields, sorted PID/name arrays and no match for a sibling directory.
$synthetic = [pscustomobject]@{
  Modules = @(
    [pscustomobject]@{ ProcessName = 'sample'; Pid = 123; FileName = 'C:\versions\old\one.dll' }
    [pscustomobject]@{ ProcessName = 'sample'; Pid = 123; FileName = 'C:\VERSIONS\OLD\bin\two.dll' }
    [pscustomobject]@{ ProcessName = 'sample'; Pid = 123; FileName = 'C:\versions\old\three.dll' }
  )
}
$result = Test-DirectoryInUse -Path 'C:\versions\old\' -Inventory $synthetic
Assert-Equal ($result.PSObject.Properties.Name -join ',') 'InUse,Pids,Names' 'step 9 result fields match pre-R70'
Assert-True $result.InUse 'step 9 recognizes the matching synthetic process'
Assert-True ($result.Pids -is [array] -and $result.Pids.Count -eq 1) 'step 9 returns one PID for three matching DLLs'
Assert-Equal $result.Pids[0] 123 'step 9 returns the matching PID'
Assert-True ($result.Names -is [array] -and $result.Names.Count -eq 1) 'step 9 returns one name for three matching DLLs'
Assert-Equal $result.Names[0] 'sample(123)' 'step 9 preserves the process label'
$result = Test-DirectoryInUse -Path 'C:\versions\ol' -Inventory $synthetic
Assert-True (!$result.InUse -and !$result.Pids.Count -and !$result.Names.Count) 'step 9 requires a directory boundary'

$scratch = Join-Path $env:USERPROFILE ('r70-stale-notice-' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
$oldDir = Join-Path $scratch 'old'
$currentDir = Join-Path $scratch 'current'
$null = New-Item -ItemType Directory -Force (Join-Path $oldDir 'bin'), (Join-Path $currentDir 'bin')
$probe = Join-Path $BuildDir 'bin\r70-probe.bin'
$holderExe = Join-Path $BuildDir 'bin\r70_holder.exe'
$bin = if ($PointerSize -eq 4) { 'bin32' } else { 'bin' }
$null = New-Item -ItemType Directory -Force (Join-Path $oldDir 'bin32')
$oldDll = Join-Path $oldDir "$bin\FusionTsf.dll"
$otherDll = Join-Path $oldDir "$(if ($PointerSize -eq 4) { 'bin' } else { 'bin32' })\FusionTsf.dll"
Copy-Item -LiteralPath $probe -Destination $otherDll
$currentDll = Join-Path $currentDir 'bin\FusionTsf.dll'
if (!(Test-Path -LiteralPath $probe -PathType Leaf)) { throw "missing test probe: $probe" }
if (!(Test-Path -LiteralPath $holderExe -PathType Leaf)) { throw "missing test helper: $holderExe" }
Copy-Item -LiteralPath $probe -Destination $oldDll -Force
Copy-Item -LiteralPath $probe -Destination $currentDll -Force

$child = $null
try {
  $start = New-Object Diagnostics.ProcessStartInfo
  $start.FileName = $holderExe
  $start.Arguments = '"' + $oldDll + '"'
  $start.WorkingDirectory = $scratch
  $start.UseShellExecute = $false
  $start.CreateNoWindow = $true
  $start.RedirectStandardInput = $true
  $start.RedirectStandardOutput = $true
  $start.RedirectStandardError = $true
  $child = [Diagnostics.Process]::Start($start)
  $loaded = $child.StandardOutput.ReadLineAsync()
  $ready = $false
  for ($i = 0; $i -lt 50; ++$i) {
    if ($loaded.Wait(100)) {
      Assert-True ($loaded.Result -eq "loaded=$oldDll") 'helper loaded the scratch FusionTsf.dll'
      $ready = $true
      break
    }
    if ($child.HasExited) { break }
  }
  if (!$ready) { throw "the helper did not report a loaded module (exit=$($child.ExitCode))" }

  # Restrict module queries to this fixture's owned child.
  function Get-Process { [CmdletBinding()] param() $child }
  # The same inventory powers step 9's Test-DirectoryInUse and the R70 detector.
  $inUseOld = Test-DirectoryInUse -Path $oldDir
  Assert-True $inUseOld.InUse 'step 9 sees the scratch version directory in use'
  Assert-True (@($inUseOld.Pids) -contains $child.Id) 'step 9 names the helper PID'
  Assert-True ((Get-FusionFileHolders $oldDll).Pids -contains $child.Id) 'file holder includes the helper'
  $unreadable = [pscustomobject]@{ Modules = @(); UnreadableCount = 1 }
  Assert-True (Test-DirectoryInUse $oldDir $unreadable -BeforeRemoval).InUse 'exclusive check keeps the version without inventory'
  . (Join-Path $SourceRoot 'tools\package\uninstall-cleanup.ps1')
  function Get-FusionLoadedModuleInventory { $unreadable }
  $cleanup = Remove-FusionUninstallVersions -InstallRoot $scratch -Version old
  Assert-True ($cleanup.Kept -contains 'old' -and (Test-Path $oldDll) -and (Test-Path $otherDll)) 'both DLLs retained'
  . (Join-Path $SourceRoot 'tools\package\host-state.ps1')
  $inUseCurrent = Test-DirectoryInUse -Path $currentDir
  Assert-Equal $inUseCurrent.InUse $false 'step 9 sees no holder for the unused current directory'

  $stale = Get-FusionStaleTsfHolders -CurrentVersionDir $currentDir -ScopeRoot $scratch
  Assert-Equal @($stale.Holders).Count 1 'detector reports one stale holder'
  if (@($stale.Holders).Count -eq 1) {
    $holder = $stale.Holders[0]
    Assert-Equal $holder.ProcessName 'r70_holder' 'detector reports the helper process name'
    Assert-Equal $holder.Pid $child.Id 'detector reports the helper PID'
    Assert-Equal $holder.SessionId $child.SessionId 'detector reports the helper session'
    Assert-Equal $holder.VersionDir $oldDir 'detector reports the scratch version directory'
  }
  $asCurrent = Get-FusionStaleTsfHolders -CurrentVersionDir $oldDir -ScopeRoot $scratch
  Assert-Equal @($asCurrent.Holders).Count 0 'detector reports nothing for the current directory'

  $report = Join-Path $scratch 'stale-tsf.tsv'
  Write-StaleTsfHolders -Stale $stale
  Assert-True (!(Test-Path -LiteralPath $report)) 'omitting the report path writes no file'
  Write-StaleTsfHolders -Stale $stale -ReportPath $report
  $expected = "r70_holder`t$($child.Id)`t$($child.SessionId)`t$oldDir`r`n"
  $bytes = [IO.File]::ReadAllBytes($report)
  Assert-Equal ([BitConverter]::ToString($bytes)) ([BitConverter]::ToString($utf8.GetBytes($expected))) 'installer report contains one ordered, BOM-free UTF-8 record'

  $unicodeName = 'app-' + [char]0x4F60
  $unicode = [pscustomobject]@{ Holders = @(
    [pscustomobject]@{ ProcessName = $unicodeName; Pid = 321; SessionId = 4; VersionDir = $oldDir }
  ) }
  Write-StaleTsfHolders -Stale $unicode -ReportPath $report
  $expected = "$unicodeName`t321`t4`t$oldDir`r`n"
  Assert-Equal ([BitConverter]::ToString([IO.File]::ReadAllBytes($report))) ([BitConverter]::ToString($utf8.GetBytes($expected))) 'installer preserves non-ASCII process names in UTF-8'
  Write-StaleTsfHolders -Stale $asCurrent -ReportPath $report
  Assert-Equal (Get-Item -LiteralPath $report).Length 0 'zero holders leave a zero-byte report'
  Write-StaleTsfHolders -Stale $stale -ReportPath $report -Guidance @('first','second')
  Assert-Equal ([IO.File]::ReadAllText("$report.notice",[Text.Encoding]::Unicode)) 'first second' 'combined registration notice'
  Write-StaleTsfHolders -Stale $asCurrent -ReportPath $report
  Assert-Equal (Get-Item -LiteralPath "$report.notice").Length 0 'no extra notice after clean setup'
} finally {
  if ($null -ne $child) {
    try {
      if (!$child.HasExited) {
        $child.StandardInput.WriteLine()
        if (!$child.WaitForExit(3000)) {
          $child.Kill()
          $null = $child.WaitForExit(3000)
        }
      }
    } catch { }
    $child.Dispose()
  }
  if (Test-Path -LiteralPath $scratch) { Remove-Item -LiteralPath $scratch -Recurse -Force -ErrorAction SilentlyContinue }
}

Write-Host ''
if ($script:Failures -eq 0) {
  Write-Host 'stale-dll-notice: PASS (1 process, report writer checked)'
  exit 0
} else {
  Write-Host ("stale-dll-notice: FAIL ({0} check(s))" -f $script:Failures) -ForegroundColor Red
  exit 1
}
