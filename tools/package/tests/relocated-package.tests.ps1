# R58 A5: the relocated-package test.
#
# Extract the built package ZIP to a temporary directory that is unrelated to any
# build path, start that package's FusionHost with FUSION_FCITX_SKIP_USER_PATH=1,
# drive it with the existing stage4a relocated mode, and confirm:
#   * the Host's LANGUAGE_MODEL line is loaded=1 and its path is inside the
#     extracted package;
#   * the stage4a mode reports the two Ziranma first candidates (the C++ mode
#     asserts 了 and 但是; this script asserts its PASS line and exit code).
#
# With -InputMethod, the profile matrix also checks the pinned addon candidate
# assertions through the same Host. The driver prints each tested first page.
#
# The Host is stopped through its own named stop event. Nothing is installed or
# registered. The extracted package, the throwaway profile and the logs remain in
# the temporary directory until the script removes them; -EvidenceDir keeps a copy
# of the Host log and the stage4a output for the task report.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File relocated-package.tests.ps1 `
#     -PackageZip <fusion-...zip> -Stage4a <build>\bin\stage4a.exe [-EvidenceDir <dir>]

param(
  [Parameter(Mandatory = $true)][string]$PackageZip,
  [Parameter(Mandatory = $true)][string]$Stage4a,
  [string]$EvidenceDir = '',
  # Empty: start the Host with no LANGUAGE/LC_* variables and only report the
  # punctuation comment. Set (for example zh_CN): pass LANGUAGE to the Host and
  # require the translated comment as well.
  [string]$Language = '',
  [string]$RequirePunctuationComment = '',
  [string]$InputMethod = '',
  [string]$ShuangpinProfile = '',
  [string]$CustomProfile = ''
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
$testTools = Join-Path $PSScriptRoot '..\..\test'
$contract = Import-PowerShellDataFile -LiteralPath (Join-Path $testTools 'name-contract.psd1')
. (Join-Path $testTools 'isolated-host.ps1')

$PackageZip = (Resolve-Path -LiteralPath $PackageZip).Path
$Stage4a = (Resolve-Path -LiteralPath $Stage4a).Path
$runRoot = Join-Path $env:TEMP ("fusion-r58-relocated-" + [Guid]::NewGuid().ToString('N').Substring(0, 8))
$packageRoot = Join-Path $runRoot 'package'
$profileRoot = Join-Path $runRoot 'profile'
$localAppData = Join-Path $profileRoot 'AppData\Local'
$roamingAppData = Join-Path $profileRoot 'AppData\Roaming'
$pipeName = 'fusion-r58-relocated-' + [Guid]::NewGuid().ToString('N').Substring(0, 8)
$scope = $pipeName
$eventName = $contract.Host.StopEventPrefix + $scope
$process = $null
$stdoutTask = $null
$stderrTask = $null
$temp = Join-Path $profileRoot 'Temp'

try {
  New-Item -ItemType Directory -Force $packageRoot, $localAppData, $roamingAppData, $temp | Out-Null
  Expand-Archive -LiteralPath $PackageZip -DestinationPath $packageRoot -Force
  $hostExe = Join-Path $packageRoot 'bin\FusionHost.exe'
  if (-not (Test-Path -LiteralPath $hostExe)) {
    throw "the package has no bin\FusionHost.exe: $hostExe"
  }
  if (-not (Test-Path -LiteralPath (Join-Path $packageRoot 'lib\libime\zh_CN.lm'))) {
    throw "the package has no lib\libime\zh_CN.lm: $packageRoot"
  }

  if ($CustomProfile) {
    $customDir = Join-Path $packageRoot 'config\fcitx5\pinyin'
    New-Item -ItemType Directory -Force $customDir | Out-Null
    Copy-Item -LiteralPath $CustomProfile -Destination (Join-Path $customDir 'sp.dat')
  }

  $psi = New-Object System.Diagnostics.ProcessStartInfo
  $psi.FileName = $hostExe
  $psi.Arguments = @($contract.Host.PipeArgument, ($contract.Host.PipePrefix + $pipeName),
    $contract.Host.StopScopeArgument, $scope) -join ' '
  $psi.WorkingDirectory = $packageRoot
  $psi.UseShellExecute = $false
  $psi.RedirectStandardError = $true
  $psi.RedirectStandardOutput = $true
  $psi.EnvironmentVariables['FUSION_FCITX_SKIP_USER_PATH'] = '1'
  $psi.EnvironmentVariables['FUSION_HOST_DIAGNOSTICS'] = '1'
  $psi.EnvironmentVariables['LOCALAPPDATA'] = $localAppData
  $psi.EnvironmentVariables['APPDATA'] = $roamingAppData
  $psi.EnvironmentVariables['USERPROFILE'] = $profileRoot
  $psi.EnvironmentVariables['TEMP'] = $temp
  $psi.EnvironmentVariables['TMP'] = $temp
  # The Host must not inherit this shell's locale overrides; each run states its
  # own. The real-locale run reports what gettext answered with no variables.
  foreach ($name in @('LANGUAGE', 'LANG', 'LC_ALL', 'LC_MESSAGES')) {
    $psi.EnvironmentVariables.Remove($name)
  }
  if ($Language) {
    $psi.EnvironmentVariables['LANGUAGE'] = $Language
  }
  $script:process = [System.Diagnostics.Process]::Start($psi)
  $stderrTask = $script:process.StandardError.ReadToEndAsync()
  $stdoutTask = $script:process.StandardOutput.ReadToEndAsync()

  $logPath = Join-Path $localAppData ("fusion-host\fusion-host-" + $script:process.Id + '.log')
  $deadline = (Get-Date).AddSeconds(20)
  $languageModelLine = $null
  while ((Get-Date) -lt $deadline) {
    if (Test-Path -LiteralPath $logPath) {
      $languageModelLine = Get-Content -LiteralPath $logPath |
        Where-Object { $_ -match 'LANGUAGE_MODEL' } | Select-Object -Last 1
      if ($languageModelLine) { break }
    }
    Start-Sleep -Milliseconds 100
  }
  if (-not $languageModelLine) {
    throw "the Host wrote no LANGUAGE_MODEL line (log: $logPath)"
  }

  # The LANGUAGE_MODEL line is written before the backend is constructed, so the
  # pipe server is not listening yet. Wait for an instance to accept a connection
  # before running the client; the probe is closed at once and stage4a makes its
  # own connection.
  $pipeDeadline = (Get-Date).AddSeconds(60)
  $pipeReady = $false
  while ((Get-Date) -lt $pipeDeadline) {
    $probe = New-Object System.IO.Pipes.NamedPipeClientStream('.', $pipeName, [System.IO.Pipes.PipeDirection]::InOut)
    try {
      $probe.Connect(250)
      $pipeReady = $true
      break
    } catch {
      Start-Sleep -Milliseconds 100
    } finally {
      $probe.Dispose()
    }
  }
  if (-not $pipeReady) {
    throw "the Host pipe did not accept a connection within 60 seconds"
  }

  $oldPipe = [Environment]::GetEnvironmentVariable($contract.Fixtures.Stage4aPipe)
  $oldCustomProfile = [Environment]::GetEnvironmentVariable($contract.Fixtures.Stage4aCustomProfile)
  $oldPunctuationComment = [Environment]::GetEnvironmentVariable($contract.Fixtures.Stage4aPunctuationComment)
  # Windows PowerShell 5.1 turns a native program's stderr into a terminating error
  # while ErrorActionPreference is Stop; the exit code and the captured text are the
  # contract here, so relax it around the driver call only.
  $previousPreference = $ErrorActionPreference
  try {
    $ErrorActionPreference = 'Continue'
    [Environment]::SetEnvironmentVariable($contract.Fixtures.Stage4aPipe, $pipeName, 'Process')
    if ($CustomProfile) {
      [Environment]::SetEnvironmentVariable($contract.Fixtures.Stage4aCustomProfile, (Resolve-Path -LiteralPath $CustomProfile).Path, 'Process')
    }
    if ($InputMethod) {
      [Environment]::SetEnvironmentVariable($contract.Fixtures.Stage4aPunctuationComment, $RequirePunctuationComment, 'Process')
      $stage4aOutput = & $Stage4a relocated-profile $InputMethod $ShuangpinProfile $ShuangpinProfile 2>&1
    } else {
      $stage4aOutput = & $Stage4a relocated 2>&1
    }
    $stage4aCode = $LASTEXITCODE
  } finally {
    $ErrorActionPreference = $previousPreference
    [Environment]::SetEnvironmentVariable($contract.Fixtures.Stage4aPipe, $oldPipe, 'Process')
    [Environment]::SetEnvironmentVariable($contract.Fixtures.Stage4aCustomProfile, $oldCustomProfile, 'Process')
    [Environment]::SetEnvironmentVariable($contract.Fixtures.Stage4aPunctuationComment, $oldPunctuationComment, 'Process')
  }
  $stage4aText = ($stage4aOutput | Out-String)
  Write-Host $stage4aText

  if ($EvidenceDir) {
    New-Item -ItemType Directory -Force $EvidenceDir | Out-Null
    Copy-Item -LiteralPath $logPath -Destination (Join-Path $EvidenceDir 'host.log') -Force
    Set-Content -LiteralPath (Join-Path $EvidenceDir 'stage4a.txt') -Value $stage4aText -Encoding UTF8
    Set-Content -LiteralPath (Join-Path $EvidenceDir 'language-model.txt') -Value $languageModelLine -Encoding UTF8
  }

  if ($stage4aCode -ne 0) {
    throw "stage4a relocated failed with exit $stage4aCode"
  }
  if (-not $InputMethod -and $stage4aText -notmatch 'PASS relocated package language model ranking') {
    throw "stage4a relocated did not report its final PASS line"
  }
  if ($languageModelLine -notmatch 'loaded=1') {
    throw "the Host did not load the language model: $languageModelLine"
  }
  $expectedRoot = (Resolve-Path -LiteralPath $packageRoot).Path
  if (-not $languageModelLine.ToLowerInvariant().Contains($expectedRoot.ToLowerInvariant())) {
    throw "the LANGUAGE_MODEL path is not inside the extracted package: $languageModelLine"
  }

  # The half-width punctuation candidate's comment is translated through the
  # chinese-addons gettext domain. Report what this run's environment selected;
  # a caller that states -RequirePunctuationComment makes it an assertion.
  if ($InputMethod) {
    if ($stage4aText -notmatch 'PASS relocated profile') { throw 'profile driver did not pass' }
    Write-Host ("PASS relocated profile package: " + $languageModelLine.Trim())
    exit 0
  }
  $commentMatch = [regex]::Match($stage4aText, 'relocated punctuation comment: (.*)')
  if (-not $commentMatch.Success) {
    throw 'stage4a relocated did not report the punctuation comment'
  }
  $punctuationComment = $commentMatch.Groups[1].Value.Trim()
  $culture = [System.Globalization.CultureInfo]::CurrentUICulture.Name
  $localeState = if ($Language) { "LANGUAGE=$Language" } else { 'no LANGUAGE/LC_*' }
  Write-Host ("punctuation comment: '{0}' ({1}; Windows UI culture {2})" -f
    $punctuationComment, $localeState, $culture)
  if ($EvidenceDir) {
    Set-Content -LiteralPath (Join-Path $EvidenceDir 'punctuation-comment.txt') `
      -Value ("{0}`n{1}`n{2}" -f $punctuationComment, $localeState, $culture) -Encoding UTF8
  }
  if ($RequirePunctuationComment -and $punctuationComment -ne $RequirePunctuationComment) {
    throw ("the punctuation comment is '{0}', not '{1}' ({2})" -f
      $punctuationComment, $RequirePunctuationComment, $localeState)
  }

  Write-Host ("PASS relocated package: " + $languageModelLine.Trim())
  exit 0
} catch {
  Write-Host ("FAIL relocated package: " + $_.Exception.Message) -ForegroundColor Red
  exit 1
} finally {
  try {
    if ($null -ne $process) {
      Stop-IsolatedTestHost -Process $process -EventName $eventName
      Write-Host "Relocated Host stopped (PID $($process.Id))."
      if ($EvidenceDir) {
        New-Item -ItemType Directory -Force $EvidenceDir | Out-Null
        if ($null -ne $stdoutTask) { Set-Content (Join-Path $EvidenceDir 'host.out.log') $stdoutTask.GetAwaiter().GetResult() }
        if ($null -ne $stderrTask) { Set-Content (Join-Path $EvidenceDir 'host.err.log') $stderrTask.GetAwaiter().GetResult() }
      }
    }
    if (Test-Path -LiteralPath $runRoot) {
      $resolved = (Resolve-Path -LiteralPath $runRoot).Path
      $prefix = [IO.Path]::GetFullPath($env:TEMP).TrimEnd('\') + '\'
      if (!$resolved.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Relocated scratch path escaped $prefix."
      }
      Remove-Item -LiteralPath $resolved -Recurse -Force
    }
  } catch {
    Write-Host "FAIL relocated package cleanup: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
  } finally {
    if ($null -ne $process) { $process.Dispose() }
  }
}
