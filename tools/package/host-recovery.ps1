# Technical recovery evidence. No registry changes, application names or input data.
# This log is independent of the opt-in Host log. Dumps, which can contain private
# data, require proof that this particular process started with diagnostics.
function Write-FusionRecoveryLog([string]$Fields) {
  try {
    $dir = Join-Path $env:LOCALAPPDATA 'fusion-tray'
    $null = [IO.Directory]::CreateDirectory($dir)
    $file = Join-Path $dir 'recovery.log'
    $line = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ') + ' ' + $Fields + [Environment]::NewLine
    $encoding = [Text.UTF8Encoding]::new($false)
    if ([IO.File]::Exists($file) -and
        ((Get-Item -LiteralPath $file).Length + $encoding.GetByteCount($line) -gt 256KB)) {
      Move-Item -LiteralPath $file -Destination "$file.1" -Force
    }
    [IO.File]::AppendAllText($file, $line, $encoding)
  } catch { Write-Warning 'Cannot append the local recovery log.' }
}

# Pin the process object before inspecting its identity. Keep that handle across
# the orderly wait so that a replacement can never become the force-stop target.
function Open-FusionRecoveryProcess($Verified, [string]$ExpectedExe) {
  $process = Get-Process -Id $Verified.Id -ErrorAction Stop
  try {
    $null = $process.Handle
    if (!$Verified.StartTime -or $process.HasExited -or
        $process.StartTime.ToFileTimeUtc() -ne $Verified.StartTime.ToFileTimeUtc() -or
        $process.SessionId -ne $Verified.SessionId -or $process.Path -ine $ExpectedExe) {
      throw 'Host identity changed during recovery.'
    }
    return $process
  } catch { $process.Dispose(); throw }
}

# A live pinned process still needs the normal stop. After exit (including
# a race while opening the handle), allow start-only recovery exclusively
# on a fresh, empty session inventory. Even an unknown owner blocks it.
function Test-FusionRecoveryNeedsStop($PinnedProcess, [scriptblock]$ReadSessionHosts) {
  if ($PinnedProcess -and !$PinnedProcess.HasExited) { return $true }
  if (@(& $ReadSessionHosts).Count -ne 0) {
    throw 'Host identity changed before recovery startup.'
  }
  return $false
}

function Save-FusionRecoveryDump([Diagnostics.Process]$Process, [string]$Reason) {
  if ($Reason -ne 'Unhealthy') { return 'none' }
  try {
    $dir = Join-Path $env:LOCALAPPDATA 'fusion-host'
    $idNumber = $Process.Id
    $log = Join-Path $dir "fusion-host-$idNumber.log"
    if (![IO.File]::Exists($log)) { return 'none' }
    $created = $Process.StartTime.ToFileTimeUtc()
    $reader = [IO.StreamReader]::new([IO.File]::Open($log, 'Open', 'Read', 'ReadWrite'))
    try { $first = $reader.ReadLine() } finally { $reader.Dispose() }
    if (!$first -or $created -le 0 -or
        $first -cnotmatch "^ts=\d+ pid=$idNumber tid=\d+ start created=$created " -or
        $Process.HasExited) { return 'none' }

    $utc = [DateTime]::UtcNow.ToString('yyyyMMddTHHmmssZ')
    $path = Join-Path $dir "fusion-host-$idNumber-$utc.dmp"
    $file = [IO.File]::Open($path, 'CreateNew', 'Write', 'None')
    $ok = $false
    try {
      $zero = [IntPtr]::Zero
      $ok = [FusionNative]::MiniDumpWriteDump($Process.Handle, $idNumber,
          $file.SafeFileHandle, 2, $zero, $zero, $zero) # MiniDumpWithFullMemory
    } finally {
      $file.Dispose()
      if (!$ok) { [IO.File]::Delete($path) }
    }
    if (!$ok) { return 'failed' }
    Get-ChildItem -LiteralPath $dir -File -Filter 'fusion-host-*.dmp' |
      Sort-Object LastWriteTimeUtc -Descending | Select-Object -Skip 2 |
      ForEach-Object { Remove-Item -LiteralPath $_.FullName -Force }
    return $path
  } catch { return 'failed' }
}
