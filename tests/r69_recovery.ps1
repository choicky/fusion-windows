param([string]$Case)
$ErrorActionPreference = 'Stop'
$root = Join-Path $env:TEMP ("r69-" + [guid]::NewGuid())
$env:LOCALAPPDATA = $root
$dir = Join-Path $root 'fusion-host'
$null = [IO.Directory]::CreateDirectory($dir)
. "$PSScriptRoot\..\tools\package\host-recovery.ps1"
if ($Case -eq 'exit_during_capture') {
  $pin = [pscustomobject]@{ HasExited = $false }
  if (!(Test-FusionRecoveryNeedsStop $pin { throw 'unexpected inventory' })) {
    throw 'Live Host bypassed the orderly stop'
  }
  $pin.HasExited = $true
  $script:reads = 0
  if (Test-FusionRecoveryNeedsStop $pin { $script:reads++ }) { throw 'Stopped an exited Host' }
  if ($script:reads -ne 1) { throw 'Start-only recovery needs a fresh inventory' }
  return
}
if ($Case -eq 'replacement_during_capture') {
  $pin = [pscustomobject]@{ HasExited = $true }
  foreach ($owner in 'verified','') {
    try {
      $null = Test-FusionRecoveryNeedsStop $pin { [pscustomobject]@{ Id = 42; User = $owner } }
    } catch {
      if ($_.Exception.Message -eq 'Host identity changed before recovery startup.') { continue }
      throw
    }
    throw 'Allowed recovery over a replacement Host'
  }
  return
}
if ($Case -eq 'guard') {
  . "$PSScriptRoot\..\tools\package\package-guard.ps1"
  [IO.File]::WriteAllText("$dir\FusionFaultHost.exe", 'fixture')
  try { Test-FusionPackageBuildPaths -PackageRoot $dir -ForbiddenPaths @($root) }
  catch { if ($_.Exception.Message -like 'Test-only FusionFaultHost*') { return }; throw }
  throw 'Packaged fault Host accepted'
}
if ($Case -eq 'rotation') {
  $log = "$root\fusion-tray\recovery.log"
  Write-FusionRecoveryLog 'cap_reached'
  [IO.File]::AppendAllText($log, ('x' * 256KB))
  Write-FusionRecoveryLog 'trigger_skipped reason=suppressed'
  if (!(Test-Path -LiteralPath "$log.1") -or (Get-Content $log -Raw) -notmatch 'trigger_skipped') {
    throw 'Recovery log did not rotate'
  }
  return
}
. "$PSScriptRoot\..\tools\package\host-state.ps1"
# Use only our own private sleeping process. No installed task or stop signal.
$child = Start-Process -FilePath "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" -WindowStyle Hidden -PassThru -ArgumentList '-NoProfile -NonInteractive -Command [IO.File]::WriteAllText((Join-Path $env:LOCALAPPDATA ''ready''), ''ready''); Start-Sleep -Seconds 60'
$target = $null
try {
  # Dumping while the loader is still changing its module list can fail
  # with ERROR_BAD_LENGTH. Wait for the fixture to reach its idle phase.
  $deadline = [DateTime]::UtcNow.AddSeconds(15)
  while (![IO.File]::Exists("$root\ready")) {
    if ($child.HasExited -or [DateTime]::UtcNow -gt $deadline) { throw 'Fixture did not start' }
    Start-Sleep -Milliseconds 50
  }
  $target = Open-FusionRecoveryProcess $child $child.Path
  $idNumber = $child.Id
  $created = $child.StartTime.ToFileTimeUtc()
  if ($Case -eq 'stale') { $created-- }
  if ($Case -ne 'off') {
    [IO.File]::WriteAllText("$dir\fusion-host-$idNumber.log", "ts=1 pid=$idNumber tid=2 start created=$created pipe=test")
  }
  if ($Case -eq 'retention') {
    foreach ($n in 1,2) {
      $old = "$dir\fusion-host-$n-old.dmp"
      [IO.File]::WriteAllText($old, 'fixture')
      [IO.File]::SetLastWriteTimeUtc($old, [DateTime]::UtcNow.AddDays(-$n))
    }
  }
  $reason = if ($Case -eq 'exited') { 'Exited' } else { 'Unhealthy' }
  $result = Save-FusionRecoveryDump $target $reason
  $files = @(Get-ChildItem -LiteralPath $dir -Filter '*.dmp')
  if ($Case -eq 'retention') {
    if ($files.Count -ne 2 -or (Test-Path -LiteralPath "$dir\fusion-host-2-old.dmp") -or
        $result -notlike "$dir\fusion-host-$idNumber-*.dmp" -or (Get-Item -LiteralPath $result).Length -lt 1MB) {
      throw "Dump or retention failed ($result)"
    }
  } elseif ($result -ne 'none' -or $files.Count) { throw 'Unexpected dump' }
} finally {
  if ($target) { $target.Dispose() }
  if (!$child.HasExited) { $child.Kill(); $child.WaitForExit() }
  $child.Dispose()
  Get-ChildItem -LiteralPath $dir -Filter '*.dmp' -File | ForEach-Object {
    Remove-Item -LiteralPath $_.FullName -Force
  }
}
