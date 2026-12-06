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
# FusionNative provides OpenEventW/SetEvent/CloseHandle; no registry reader is used.
. (Join-Path $PSScriptRoot '..\host-state.ps1')

$PackageZip = (Resolve-Path -LiteralPath $PackageZip).Path
$Stage4a = (Resolve-Path -LiteralPath $Stage4a).Path
$runRoot = Join-Path $env:TEMP ("fusion-r58-relocated-" + [Guid]::NewGuid().ToString('N').Substring(0, 8))
$packageRoot = Join-Path $runRoot 'package'
$profileRoot = Join-Path $runRoot 'profile'
$localAppData = Join-Path $profileRoot 'AppData\Local'
$roamingAppData = Join-Path $profileRoot 'AppData\Roaming'
$pipeName = 'fusion-r58-relocated-' + [Guid]::NewGuid().ToString('N').Substring(0, 8)
$scope = $pipeName
$eventName = 'Local\FusionHost-stop-' + $scope
$process = $null

function Stop-TestHost {
  if ($null -ne $script:process -and -not $script:process.HasExited) {
    $handle = [FusionNative]::OpenEventW(0x0002, $false, $eventName) # EVENT_MODIFY_STATE
    if ($handle -ne [IntPtr]::Zero) {
      [void][FusionNative]::SetEvent($handle)
      [void][FusionNative]::CloseHandle($handle)
    }
    if (-not $script:process.WaitForExit(20000)) {
      Stop-Process -Id $script:process.Id -Force -ErrorAction SilentlyContinue
      [void]$script:process.WaitForExit(5000)
    }
  }
}

try {
  New-Item -ItemType Directory -Force $packageRoot, $localAppData, $roamingAppData | Out-Null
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
  $psi.Arguments = '--pipe-name \\.\pipe\' + $pipeName + ' --stop-event-scope ' + $scope
  $psi.WorkingDirectory = $packageRoot
  $psi.UseShellExecute = $false
  $psi.RedirectStandardError = $true
  $psi.RedirectStandardOutput = $true
  # Two shapes exist for this table: EnvironmentVariables on the .NET Framework
  # surface, Environment on the newer one, where the former is null. Bind whichever
  # exists so the Host still receives its isolated profile on either runtime.
  $vars = $psi.EnvironmentVariables
  if ($null -eq $vars) { $vars = $psi.Environment }
  $vars['FUSION_FCITX_SKIP_USER_PATH'] = '1'
  $vars['FUSION_HOST_DIAGNOSTICS'] = '1'
  $vars['LOCALAPPDATA'] = $localAppData
  $vars['APPDATA'] = $roamingAppData
  $vars['USERPROFILE'] = $profileRoot
  # The Host must not inherit this shell's locale overrides; each run states its
  # own. The real-locale run reports what gettext answered with no variables.
  foreach ($name in @('LANGUAGE', 'LANG', 'LC_ALL', 'LC_MESSAGES')) {
    $vars.Remove($name)
  }
  if ($Language) {
    $vars['LANGUAGE'] = $Language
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

  $oldPipe = $env:FUSION_STAGE4A_INTEGRATION_PIPE
  $oldCustomProfile = $env:FUSION_STAGE4A_CUSTOM_PROFILE
  $oldPunctuationComment = $env:FUSION_STAGE4A_PUNCTUATION_COMMENT
  # Windows PowerShell 5.1 turns a native program's stderr into a terminating error
  # while ErrorActionPreference is Stop; the exit code and the captured text are the
  # contract here, so relax it around the driver call only.
  $previousPreference = $ErrorActionPreference
  try {
    $ErrorActionPreference = 'Continue'
    $env:FUSION_STAGE4A_INTEGRATION_PIPE = $pipeName
    if ($CustomProfile) {
      $env:FUSION_STAGE4A_CUSTOM_PROFILE = (Resolve-Path -LiteralPath $CustomProfile).Path
    }
    if ($InputMethod) {
      $env:FUSION_STAGE4A_PUNCTUATION_COMMENT = $RequirePunctuationComment
      $stage4aOutput = & $Stage4a relocated-profile $InputMethod $ShuangpinProfile $ShuangpinProfile 2>&1
    } else {
      $stage4aOutput = & $Stage4a relocated 2>&1
    }
    $stage4aCode = $LASTEXITCODE
  } finally {
    $ErrorActionPreference = $previousPreference
    $env:FUSION_STAGE4A_INTEGRATION_PIPE = $oldPipe
    $env:FUSION_STAGE4A_CUSTOM_PROFILE = $oldCustomProfile
    $env:FUSION_STAGE4A_PUNCTUATION_COMMENT = $oldPunctuationComment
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
  Stop-TestHost
  if (Test-Path -LiteralPath $runRoot) {
    Remove-Item -LiteralPath $runRoot -Recurse -Force -ErrorAction SilentlyContinue
  }
}
