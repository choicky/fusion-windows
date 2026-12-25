$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
$repo = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$contract = Import-PowerShellDataFile -LiteralPath (Join-Path $PSScriptRoot 'name-contract.psd1')

function Read-Source([string]$Path) {
    Get-Content -LiteralPath (Join-Path $repo $Path) -Raw -Encoding UTF8
}

function Assert-Fixtures([string]$Path, [hashtable]$Counts) {
    $pattern = '\b(?:getenv|_wgetenv|env_value|GetEnvironmentVariable)\(\s*L?"(FUSION_[A-Z0-9_]+)"'
    $actual = @([regex]::Matches((Read-Source $Path), $pattern) | ForEach-Object { $_.Groups[1].Value } | Sort-Object)
    $expected = @(foreach ($key in $Counts.Keys) {
        for ($i = 0; $i -lt $Counts[$key]; ++$i) { $contract.Fixtures[$key] }
    })
    if (($actual -join ',') -cne (($expected | Sort-Object) -join ',')) {
        throw "$Path fixture names disagree. Expected [$($expected -join ', ')], observed [$($actual -join ', ')]."
    }
}

function Assert-HostName([string]$Path, [string]$Pattern, [string]$Expected, [switch]$Prefix) {
    $match = [regex]::Match((Read-Source $Path), $Pattern)
    $actual = $match.Groups[1].Value.Replace('\\', '\')
    if (!$match.Success -or (!$Prefix -and $actual -cne $Expected) -or
        ($Prefix -and !$actual.StartsWith($Expected, [StringComparison]::Ordinal))) {
        throw "$Path endpoint name disagrees. Expected '$Expected', observed '$actual'."
    }
}

Assert-Fixtures 'tests/stage4a_ipc.cpp' @{ Stage4aPipe = 4; Stage4aSkip = 2; Stage4aCustomProfile = 1; Stage4aPunctuationComment = 1 }
Assert-Fixtures 'tests/stage4b_host_process.cpp' @{ Stage4bSkip = 3 }
Assert-Fixtures 'tests/settings_save_while_composing.cpp' @{ NativeSettings = 2 }
Assert-Fixtures 'tests/punctuation_editor.cpp' @{ NativePunctuation = 1 }
Assert-Fixtures 'tests/quickphrase_editor.cpp' @{ NativeQuickPhrase = 1 }
$core = 'src/settings-winui3/FusionSettings.Core.Tests'
Assert-Fixtures "$core/Program.cs" @{ CorePipe = 1; CoreProfile = 10; CoreGlobalExpect = 1; CorePresentationExpect = 1; CorePunctuationExpect = 1 }
Assert-Fixtures "$core/IntegrationTests.cs" @{ CorePipe = 1 }
Assert-Fixtures "$core/WorkspaceTests.cs" @{ CorePipe = 1 }
Assert-Fixtures "$core/CustomPhraseTests.cs" @{ CorePhraseFallback = 1 }

Assert-HostName 'src/host/main.cpp' 'parse_pipe_name[\s\S]*?parse_argument\(arguments, L"([^"]+)"\)' $contract.Host.PipeArgument
Assert-HostName 'src/host/main.cpp' 'stop_scope\s*=\s*parse_argument\(arguments, L"([^"]+)"\)' $contract.Host.StopScopeArgument
Assert-HostName 'src/host/host_server.cpp' 'const std::wstring name = L"([^"]+)" \+ suffix;' $contract.Host.StopEventPrefix
Assert-HostName 'src/ipc/pipe_security.hpp' 'default_pipe_name_prefix = L"(.*?(?=FusionHost))' $contract.Host.PipePrefix

$runner = Read-Source 'tools/test/run-all-isolated.ps1'
foreach ($item in @(
    @{ Key = 'Fixtures'; Names = @('Stage4aPipe', 'NativeSettings', 'NativePunctuation', 'NativeQuickPhrase', 'CorePipe', 'CoreProfile', 'Values') }
    @{ Key = 'Host'; Names = @('PipeArgument', 'StopScopeArgument', 'PipePrefix', 'StopEventPrefix') }
)) {
    $pattern = '\$contract\.' + $item.Key + '\.(\w+)'
    $actual = @([regex]::Matches($runner, $pattern) | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
    if (($actual -join ',') -cne (($item.Names | Sort-Object) -join ',')) {
        throw "Runner $($item.Key) contract usage disagrees. Observed [$($actual -join ', ')]."
    }
}
if ($runner -notmatch 'Import-PowerShellDataFile -LiteralPath \$fixtureFile' -or
    $runner -notmatch '\$fixtureFile = Join-Path \$PSScriptRoot ''name-contract.psd1''' ) {
    throw 'The runner must load the name contract.'
}

$tray = Read-Source 'src/tray/recovery.hpp'
$restart = Read-Source 'tools/package/restart-host.ps1'
foreach ($key in 'Automatic','Reason','ObservedPid') {
    $name = [regex]::Escape($contract.Tray[$key])
    if ($tray -cnotmatch (" -$name\b") -or $restart -cnotmatch ("\]\x24$name\b")) {
        throw "Tray restart parameter disagrees: $key"
    }
}

$install = 'tools/package/install.ps1'
$nsi = 'tools/installer/fusion-installer.nsi'
Assert-HostName $install '(?m)^\s*\[string\]\$(\w+)\s*=.+\r?\n\)' $contract.Installer.StaleTsfReportParameter
Assert-HostName $install '(?m)^\s*\$reportRow = "([^"]+)"' $contract.Installer.StaleTsfReportRow
Assert-HostName $nsi '(?m)^!define STALE_TSF_REPORT_PARAMETER "([^"]+)"' $contract.Installer.StaleTsfReportParameter
Assert-HostName $nsi '(?m)^!define STALE_TSF_REPORT_FORMAT "([^"]+)"' $contract.Installer.StaleTsfReportFormat
$installerSource = Read-Source $install
$wrapper = Read-Source $nsi
if ($installerSource -cnotmatch '\$reportRow -f \$holder\.ProcessName, \$holder\.Pid, \$holder\.SessionId, \$holder\.VersionDir' -or
    $installerSource -cnotmatch '\[IO\.File\]::WriteAllLines\(\$ReportPath, \$rows, \[Text\.UTF8Encoding\]::new\(\$false\)\)' -or
    $installerSource -cnotmatch ('Write-StaleTsfHolders -Stale \$stale -ReportPath \$' + $contract.Installer.StaleTsfReportParameter + '\b') -or
    $wrapper -cnotmatch '(?m)^!define STALE_TSF_REPORT_UTF8 65001\r?$' -or
    $wrapper -cnotmatch '(?m)^!define STALE_TSF_REPORT_TAB 9\r?$' -or
    $wrapper -cnotmatch '(?m)^!define STALE_TSF_REPORT_LF 10\r?$' -or
    $wrapper -cnotmatch 'nsExec::ExecToLog .*-\$\{STALE_TSF_REPORT_PARAMETER\} "\$\{STALE_TSF_REPORT\}"' -or
    $wrapper -cnotmatch 'FileOpen \$0 "\$\{STALE_TSF_REPORT\}" r' -or
    $wrapper -cnotmatch 'MultiByteToWideChar\(i \$\{STALE_TSF_REPORT_UTF8\}' -or
    $wrapper -cnotmatch '\$2 == \$\{STALE_TSF_REPORT_TAB\}' -or
    $wrapper -cnotmatch '\$2 == \$\{STALE_TSF_REPORT_LF\}') {
    throw 'Installer stale-holder report contract disagrees.'
}

$cmakeText = Read-Source 'CMakeLists.txt'
$guardText = Read-Source 'tools/package/package-guard.ps1'
foreach ($key in 'MeasurementBenchmark','RefreshBenchmark') {
    $benchmark = $contract.$key
    $target = [IO.Path]::GetFileNameWithoutExtension($benchmark)
    if (!$cmakeText.Contains("add_executable($target ") -or !$guardText.Contains("-ieq '$benchmark'")) {
        throw "Test-only measurement target ($key) and package guard disagree."
    }
}
Write-Output 'PASS R68 fixture, Host and installer name contract'
