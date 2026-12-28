#Requires -Version 5.1
<#
.SYNOPSIS
Run the Windows Release CTest, Core and package suites serially inside a fresh run root.
.PARAMETER BuildDir
Configured and built Release CMake tree.
.PARAMETER PackageZip
Windows package built from this checkout's HEAD.
.PARAMETER SettingsPublishDir
Published Settings App files for package resource checks.
.PARAMETER RuntimeRoot
Canonical Release native runtime.
.PARAMETER VcpkgRoot
Pinned vcpkg checkout with installed x64-windows dependencies.
.PARAMETER UpstreamRoot
Pinned source root containing fcitx5-chinese-addons and its English manifest.
.PARAMETER OutputRoot
Parent directory for new run roots, logs and result files.
.PARAMETER DotnetExe
Full path to the .NET SDK executable. An unavailable SDK fails its dependent suites.
.PARAMETER ExpectedCommit
Full release commit SHA. If supplied, any mismatch or dirty worktree refuses the run.
.PARAMETER TraditionalBaseline
Optional extracted baseline package for interleaved timings with TraditionalMatrix.
.PARAMETER TraditionalMatrix
Check all packaged output standards, restart, learning and damaged fixtures over private pipes.
.PARAMETER FullKeyMatrix
Run the existing full key matrix after the baseline.
.PARAMETER Soak
Run the existing one-minute, four-client soak after the baseline.
.PARAMETER RelocatedMatrix
Run the pinned Pinyin and Shuangpin profile matrix after the baseline.
.OUTPUTS
A console summary plus an isolated run directory containing environment, suite
and Host logs, CTest JSON and JUnit, and all scratch state.
.NOTES
Exits 0 only if every selected check passed and its evidence is present. Exits 1
on a failed, skipped, missing or Not Run result, or on isolation or cleanup
failure. Independent suites continue after a suite failure. Setup or release
identity failure refuses execution.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$BuildDir,
    [Parameter(Mandatory = $true)][string]$PackageZip,
    [Parameter(Mandatory = $true)][string]$SettingsPublishDir,
    [Parameter(Mandatory = $true)][string]$RuntimeRoot,
    [Parameter(Mandatory = $true)][string]$VcpkgRoot,
    [Parameter(Mandatory = $true)][string]$UpstreamRoot,
    [Parameter(Mandatory = $true)][string]$OutputRoot,
    [Parameter(Mandatory = $true)][string]$DotnetExe,
    [string]$ExpectedCommit = '',
    [string]$TraditionalBaseline = '',
    [switch]$TraditionalMatrix,
    [switch]$FullKeyMatrix,
    [switch]$Soak,
    [switch]$RelocatedMatrix
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
$repo = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$fixtureFile = Join-Path $PSScriptRoot 'name-contract.psd1'
$contract = Import-PowerShellDataFile -LiteralPath $fixtureFile
. (Join-Path $PSScriptRoot 'isolated-host.ps1')
. (Join-Path $PSScriptRoot 'sdk-markers.ps1')

$runRoot = Join-Path ([IO.Path]::GetFullPath($OutputRoot)) ('r68-' + [guid]::NewGuid().ToString('N').Substring(0, 12))
$null = New-Item -ItemType Directory -Path $runRoot
$log = Join-Path $runRoot 'run.log'
$failures = New-Object 'System.Collections.Generic.List[string]'
$summary = New-Object 'System.Collections.Generic.List[string]'
$winPS = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
$powerShellArgs = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File')
$inheritedFusion = @{}
Get-ChildItem Env:FUSION_* | ForEach-Object { $inheritedFusion[$_.Name] = $_.Value }
$environment = @{}
$fusionBySuite = @{}
$sdkMarkerFailure = $false
$sdkChecks = 0
$sdkVersion = ''

function Write-RunLog([string]$Line) {
    Add-Content -LiteralPath $log -Value $Line -Encoding UTF8
    Write-Host $Line
}

function Add-Failure([string]$Name, [string]$Reason, [string]$Status = 'FAIL') {
    $record = "$Status $Name - $Reason"
    $failures.Add($record)
    Write-RunLog $record
}

function Resolve-Input([string]$Path, [string]$Type) {
    if (!(Test-Path -LiteralPath $Path -PathType $Type)) { throw "Missing $Type input '$Path'." }
    (Resolve-Path -LiteralPath $Path).Path
}

function New-Profile([string]$Suite, [switch]$Core) {
    $root = Join-Path $runRoot $Suite
    $user = if ($Core) { Join-Path $root 'User' } else { $root }
    $appData = Join-Path $user 'AppData\Roaming'
    $localData = Join-Path $root 'AppData\Local'
    $temp = Join-Path $root 'Temp'
    $null = New-Item -ItemType Directory -Force -Path $appData, $localData, $temp
    $nugetDir = Join-Path $appData 'NuGet'
    $null = New-Item -ItemType Directory -Path $nugetDir -Force
    Copy-Item -LiteralPath $nugetConfig -Destination (Join-Path $nugetDir 'NuGet.Config')
    @{ APPDATA = $appData; LOCALAPPDATA = $localData; USERPROFILE = $user; TEMP = $temp; TMP = $temp }
}

function New-Child([string]$Label, [string]$Exe, [string[]]$Arguments,
                   [hashtable]$Profile) {
    $Fusion = if ($fusionBySuite.ContainsKey($Label)) { $fusionBySuite[$Label] } else { @{} }
    $start = New-Object Diagnostics.ProcessStartInfo
    $start.FileName = $Exe
    $start.WorkingDirectory = $Profile.USERPROFILE
    $start.Arguments = (@(foreach ($arg in $Arguments) {
        '"' + ($arg -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"'
    }) -join ' ')
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $vars = $start.EnvironmentVariables
    $vars.Remove('SKIP_FCITX_USER_PATH')
    foreach ($name in @($environment.Keys) + @($Profile.Keys)) {
        $value = if ($Profile.ContainsKey($name)) { $Profile[$name] } else { $environment[$name] }
        $vars[$name] = $value
    }
    $keys = @($inheritedFusion.Keys) + @($contract.Fixtures.Values) + @($Fusion.Keys) +
        @('FUSION_HOST_DIAGNOSTICS', 'FUSION_TSF_DIAGNOSTICS', 'FUSION_TSF_LOG', 'FUSION_FCITX_SKIP_USER_PATH')
    $lines = foreach ($name in $keys | Sort-Object -Unique) {
        $vars.Remove($name)
        if ($Fusion.ContainsKey($name)) { $vars[$name] = $Fusion[$name] }
        $before = if ($inheritedFusion.ContainsKey($name)) { $inheritedFusion[$name] } else { '<unset>' }
        $after = if ($vars.ContainsKey($name)) { $vars[$name] } else { '<unset>' }
        "$name inherited=$before effective=$after"
    }
    $profileLines = foreach ($name in $Profile.Keys | Sort-Object) { "$name=$($Profile[$name])" }
    @($profileLines) + @($lines) | Set-Content -LiteralPath (Join-Path $runRoot "$Label.environment.log") -Encoding UTF8
    $process = [Diagnostics.Process]::Start($start)
    [pscustomobject]@{
        Process = $process
        Stdout = $process.StandardOutput.ReadToEndAsync()
        Stderr = $process.StandardError.ReadToEndAsync()
        Label = $Label
    }
}

function Save-ChildOutput($Child) {
    if (!$Child.Process.HasExited) { throw "$($Child.Label) is still running." }
    $out = $Child.Stdout.GetAwaiter().GetResult()
    $err = $Child.Stderr.GetAwaiter().GetResult()
    Set-Content -LiteralPath (Join-Path $runRoot "$($Child.Label).out.log") -Value $out -Encoding UTF8
    Set-Content -LiteralPath (Join-Path $runRoot "$($Child.Label).err.log") -Value $err -Encoding UTF8
    [pscustomobject]@{ Code = $Child.Process.ExitCode; Out = $out; Err = $err }
}

function Invoke-Child([string]$Label, [string]$Exe, [string[]]$Arguments,
                      [hashtable]$Profile, [switch]$CheckSdk) {
    $child = $null
    $previous = $ErrorActionPreference
    try {
        $child = New-Child $Label $Exe $Arguments $Profile
        $ErrorActionPreference = 'Continue'
        $child.Process.WaitForExit()
        $result = Save-ChildOutput $child
    } finally {
        $ErrorActionPreference = $previous
        if ($null -ne $child) { $child.Process.Dispose() }
    }
    if ($CheckSdk) {
        # --version takes the short CLI path. Every subsequent SDK invocation,
        # including the first restore, is checked after its process exits too.
        $version = if ($Label -eq 'sdk-version') { $result.Out.Trim() } else { $sdkVersion }
        try {
            Assert-SdkIsolationMarkers $environment $sdkBefore $version
            ++$script:sdkChecks
            Write-RunLog "SDK isolation self-check passed after $Label."
        } catch {
            $script:sdkMarkerFailure = $true
            Add-Failure 'SDK isolation self-check' "$Label emitted forbidden markers or its evidence could not be read. $($_.Exception.Message)"
            throw
        }
    }
    $result
}

function Invoke-WithHost([string]$Label, [hashtable]$Profile, [string]$Pipe,
                         [scriptblock]$Action) {
    $scope = $Pipe
    $pipePath = $contract.Host.PipePrefix + $Pipe
    $eventName = $contract.Host.StopEventPrefix + $scope
    $child = $null
    try {
        $hostExe = Join-Path $packageRoot 'bin\FusionHost.exe'
        $arguments = @($contract.Host.PipeArgument, $pipePath, $contract.Host.StopScopeArgument, $scope)
        $child = New-Child "$Label-host" $hostExe $arguments $Profile
        Write-RunLog "$Label Host PID $($child.Process.Id) pipe=$pipePath stop=$eventName"
        $deadline = [DateTime]::UtcNow.AddSeconds(30)
        $ready = $false
        while (!$child.Process.HasExited -and [DateTime]::UtcNow -lt $deadline) {
            $probe = New-Object IO.Pipes.NamedPipeClientStream('.', $Pipe, [IO.Pipes.PipeDirection]::InOut)
            try {
                $probe.Connect(200)
                $ready = $true
                break
            } catch [TimeoutException] {
                Start-Sleep -Milliseconds 100
            } finally { $probe.Dispose() }
        }
        if (!$ready) { throw "$Label Host not ready on $pipePath." }
        & $Action
    } finally {
        if ($null -ne $child) {
            try {
                Stop-IsolatedTestHost -Process $child.Process -EventName $eventName
                Write-RunLog "$Label Host stopped (PID $($child.Process.Id))."
            } catch { Add-Failure "$Label Host cleanup" $_.Exception.Message }
            finally {
                if ($child.Process.HasExited) { $null = Save-ChildOutput $child }
                $child.Process.Dispose()
            }
        }
    }
}

function Assert-ChildPassed($Result, [string]$Name) {
    if ($Result.Code -ne 0) { throw "$Name exited $($Result.Code). See $Name.out.log and $Name.err.log." }
}

function New-PrivatePipe([string]$Suite) {
    "fusion-r68-$Suite-$([guid]::NewGuid().ToString('N'))"
}

function Read-CtestResults($Inventory, $Result) {
    $tallies = @{ Passed = 0; Failed = 0; Skipped = 0; 'Not Run' = 0 }
    $actual = @{}
    $junitFile = Join-Path $runRoot 'ctest.junit.xml'
    if (Test-Path -LiteralPath $junitFile -PathType Leaf) {
        [xml]$xml = Get-Content -LiteralPath $junitFile -Raw
        foreach ($row in $xml.SelectNodes('/testsuite/testcase | /testsuites/testsuite/testcase')) {
            $name = $row.GetAttribute('name')
            if ($actual.ContainsKey($name)) { Add-Failure $name 'Duplicate CTest JUnit result.' }
            $actual[$name] = $row
        }
    }
    $native = @{}
    if ($null -ne $Result) {
        foreach ($line in ($Result.Out -split '\r?\n')) {
            if ($line -match '^\s*\d+/\d+\s+Test\s+#\d+:\s+(.+?)\s+\.{2,}\s*\*{3}(Skipped|Not Run|Disabled)\b') {
                $native[$Matches[1]] = $Matches[2]
            }
        }
    }
    $registered = @{}
    foreach ($test in $Inventory) {
        $name = $test.name
        if ($registered.ContainsKey($name)) { Add-Failure $name 'Duplicate registration.' }
        $registered[$name] = $true
        $row = $actual[$name]
        $reason = ''
        if ($null -eq $row) {
            $status = 'Not Run'
            $reason = 'Missing CTest JUnit evidence.'
        } elseif ($row.GetAttribute('status') -eq 'run' -and !$row.SelectSingleNode('failure|error|skipped')) {
            $status = 'Passed'
        } elseif ($row.SelectSingleNode('failure|error')) {
            $status = 'Failed'
            $reason = 'CTest reported a test failure.'
        } else {
            $status = if ($native[$name] -eq 'Skipped') { 'Skipped' } else { 'Not Run' }
            $skip = $row.SelectSingleNode('skipped')
            $reason = if ($skip) { $skip.GetAttribute('message') } else { 'No passing result.' }
        }
        ++$tallies[$status]
        if ($status -ne 'Passed') { Add-Failure "CTest $name" $reason $status }
    }
    foreach ($name in $actual.Keys) {
        if (!$registered.ContainsKey($name)) { Add-Failure "CTest $name" 'Unregistered JUnit test.' }
    }
    if ($null -ne $Result -and $Result.Code -ne 0) { Add-Failure CTest "Exited $($Result.Code)." }
    $summary.Add("CTest registered=$($Inventory.Count) passed=$($tallies.Passed) failed=$($tallies.Failed) skipped=$($tallies.Skipped) Not Run=$($tallies['Not Run'])")
}

function Read-CoreResults($Result) {
    $pass = [regex]::Match($Result.Out, '(?m)^PASS (\d+) checks\r?$')
    $fail = [regex]::Match($Result.Out, '(?m)^FAIL (\d+) of (\d+) checks\r?$')
    $skip = [regex]::Matches($Result.Out, '(?m)^-- (.+?): SKIPPED \((.+?)\)\r?$')
    foreach ($record in $skip) { Add-Failure "Core $($record.Groups[1].Value)" $record.Groups[2].Value 'Skipped' }
    if ($pass.Success) {
        $count = $pass.Groups[1].Value
        $summary.Add("Core passed=$count/$count skipped sections=$($skip.Count)")
    } elseif ($fail.Success) {
        $count = [int]$fail.Groups[2].Value
        $failed = [int]$fail.Groups[1].Value
        $summary.Add("Core passed=$($count - $failed)/$count skipped sections=$($skip.Count)")
        foreach ($record in [regex]::Matches($Result.Out, '(?m)^  - (.+?)\r?$')) {
            Add-Failure "Core $($record.Groups[1].Value)" 'Harness assertion failed.'
        }
        Add-Failure Core "$failed assertions failed."
    } else {
        Add-Failure Core 'Missing harness summary.'
        $summary.Add('Core passed=unknown/unknown')
    }
    if ($Result.Code -ne 0) { Add-Failure Core "Exited $($Result.Code)." }
}

function Build-ManagedTarget([string]$Label, [string]$Project, [string]$Assembly, [hashtable]$Profile) {
    $artifacts = Join-Path $runRoot "$Label-artifacts"
    $common = @((Join-Path $repo $Project), '--artifacts-path', $artifacts, '-p:TargetFrameworks=net10.0',
        "-p:RestoreConfigFile=$nugetConfig", '-p:NuGetAudit=false', '-m:1', '-nr:false')
    $restore = Invoke-Child "$Label-restore" $DotnetExe (@('restore', '--configfile', $nugetConfig) + $common) $Profile -CheckSdk
    Assert-ChildPassed $restore "$Label-restore"
    $build = Invoke-Child "$Label-build" $DotnetExe (@('build', '-c', 'Release', '--no-restore') + $common) $Profile -CheckSdk
    Assert-ChildPassed $build "$Label-build"
    $files = @(Get-ChildItem -LiteralPath (Join-Path $artifacts 'bin') -File -Filter $Assembly -Recurse)
    if ($files.Count -ne 1) { throw "Expected one $Assembly in $artifacts, found $($files.Count)." }
    $files[0].FullName
}

function Read-PackageResults([string]$Name, $Result, [int]$Expected) {
    $passed = 0
    $failed = 0
    foreach ($line in ($Result.Out -split '\r?\n')) {
        if ($line -match '^PASS\s+(\d+) (?:package resource )?checks?\b') { $passed += [int]$Matches[1] }
        elseif ($line -match '^PASS\s+') { ++$passed }
        elseif ($line -match '^\s*FAIL\s+(.+)$') {
            ++$failed
            Add-Failure "$Name $($Matches[1])" 'Package assertion failed.'
        }
    }
    $summary.Add("$Name passed=$passed failed=$failed exit=$($Result.Code)")
    if ($Result.Code -ne 0) { Add-Failure $Name "Exited $($Result.Code)." }
    if ($passed + $failed -ne $Expected) { Add-Failure $Name "Expected $Expected result records, found $($passed + $failed)." }
}

Write-RunLog "R68 output $runRoot"
try {
    $head = (& git --no-optional-locks -C $repo rev-parse HEAD | Out-String).Trim()
    if ($LASTEXITCODE -ne 0 -or $head -notmatch '^[a-f0-9]{40}$') { throw 'Cannot read checkout HEAD.' }
    $dirty = (& git --no-optional-locks -C $repo status --porcelain=v1 --untracked-files=all | Out-String).Trim()
    if ($LASTEXITCODE -ne 0) { throw 'Cannot read worktree status.' }
    Write-RunLog "HEAD=$head"
    Write-RunLog "worktree dirty=$([bool]$dirty)"
    if ($dirty) { Write-RunLog $dirty }
    if ($ExpectedCommit -and ($ExpectedCommit -ine $head -or $dirty)) {
        if ($ExpectedCommit -ine $head) { Add-Failure 'release-evidence HEAD' "Expected $ExpectedCommit, observed $head." }
        if ($dirty) { Add-Failure 'release-evidence worktree' 'Checkout is dirty.' }
        exit 1
    }
    Write-RunLog "Windows UI culture=$((Get-UICulture).Name)"
    Write-RunLog "Windows PowerShell=$winPS version=$($PSVersionTable.PSVersion)"
    foreach ($key in @('LANG', 'LANGUAGE', 'LC_ALL', 'LC_MESSAGES')) {
        $value = [Environment]::GetEnvironmentVariable($key)
        if ($null -eq $value) { $value = '<unset>' }
        Write-RunLog "$key=$value"
    }

    $nugetConfig = Join-Path $runRoot 'NuGet.Config'
    Set-Content -LiteralPath $nugetConfig -Encoding UTF8 -Value '<configuration><packageSources><clear /></packageSources></configuration>'
    $environment = @{
        DOTNET_CLI_HOME = (Join-Path $runRoot 'dotnet-home')
        DOTNET_ADD_GLOBAL_TOOLS_TO_PATH = 'false'
        DOTNET_CLI_TELEMETRY_OPTOUT = 'true'
        DOTNET_NOLOGO = 'true'
        DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE = 'true'
        DOTNET_GENERATE_ASPNET_CERTIFICATE = 'false'
        DOTNET_SKIP_WORKLOAD_INTEGRITY_CHECK = 'true'
        DOTNET_CLI_PERF_LOG = 'false'
        DOTNET_PERFLOG_DIR = ''
        DOTNET_HOST_TRACE = '0'
        DOTNET_HOST_TRACEFILE = (Join-Path $runRoot 'unexpected-dotnet-host-trace.log')
        COREHOST_TRACE = '0'
        NUGET_PACKAGES = (Join-Path $runRoot 'nuget-packages')
        NUGET_HTTP_CACHE_PATH = (Join-Path $runRoot 'nuget-http')
        NuGetAudit = 'false'
        MSBuildEnableWorkloadResolver = 'false'
        DOTNET_SDK_VULNERABILITY_CHECK_DISABLE = 'true'
        MSBUILDDISABLENODEREUSE = '1'
    }
    $null = New-Item -ItemType Directory -Path $environment.DOTNET_CLI_HOME, $environment.NUGET_PACKAGES, $environment.NUGET_HTTP_CACHE_PATH
    foreach ($key in $environment.Keys | Sort-Object) { Write-RunLog "$key=$($environment[$key])" }
    Write-RunLog "NuGet.Config=$nugetConfig (sources cleared)"

    $profiles = @{
        CTest = New-Profile 'native'
        Backup = New-Profile 'backup'
        Words = New-Profile 'r87'
        Core = New-Profile 'core' -Core
        Package = New-Profile 'package-work'
        Relocated = New-Profile 'relocated-work'
    }
    $ctestPipe = New-PrivatePipe 'ctest'
    $corePipe = New-PrivatePipe 'core'
    $fusionBySuite = @{
        'ctest-host' = @{ FUSION_FCITX_SKIP_USER_PATH = '1' }
        ctest = @{}
        core = @{}
    }
    $fusionBySuite.ctest[$contract.Fixtures.Stage4aPipe] = $ctestPipe
    foreach ($key in @($contract.Fixtures.NativeSettings, $contract.Fixtures.NativePunctuation, $contract.Fixtures.NativeQuickPhrase)) {
        $fusionBySuite.ctest[$key] = $profiles.CTest.USERPROFILE
    }
    $fusionBySuite.core[$contract.Fixtures.CorePipe] = $corePipe
    $fusionBySuite.core[$contract.Fixtures.Stage4aPipe] = $corePipe
    $fusionBySuite.core[$contract.Fixtures.CoreProfile] = Split-Path -Parent $profiles.Core.USERPROFILE

    $backupPipe = New-PrivatePipe 'backup'
    $fusionBySuite['backup-input'] = @{ $contract.Fixtures.Stage4aPipe = $backupPipe }
    $fusionBySuite['backup-export'] = @{ $contract.Fixtures.CorePipe = $backupPipe }

    foreach ($name in @('CTest', 'Core', 'Backup', 'Words', 'Package', 'Relocated')) {
        $probeArgs = $powerShellArgs + @((Join-Path $PSScriptRoot 'known-folders.ps1'), '-RunRoot', $runRoot)
        $probe = Invoke-Child "$name-known-folders" $winPS $probeArgs $profiles[$name]
        Write-RunLog "$name known folders"
        foreach ($line in ($probe.Out -split '\r?\n' | Where-Object { $_ })) { Write-RunLog $line }
        if ($probe.Code -ne 0) { throw "$name known-folder probe failed. $($probe.Err.Trim())" }
    }
    $groups = Invoke-Child 'token-groups' (Join-Path $env:SystemRoot 'System32\whoami.exe') @('/groups') $profiles.CTest
    Assert-ChildPassed $groups 'token-groups'
    Write-RunLog $groups.Out.TrimEnd()

    $sdkOK = $false
    try {
        if ($DotnetExe -notmatch '^[A-Za-z]:[\\/]') { throw 'SDK path must be absolute.' }
        $DotnetExe = Resolve-Input $DotnetExe 'Leaf'
        $sdkBefore = Get-SdkPersistentState
        $sdk = Invoke-Child 'sdk-version' $DotnetExe @('--version') $profiles.Core -CheckSdk
        Assert-ChildPassed $sdk 'sdk-version'
        $sdkVersion = $sdk.Out.Trim()
        Write-RunLog ".NET SDK=$DotnetExe version=$sdkVersion"
        $sdkOK = $true
    } catch {
        if ($sdkMarkerFailure) { throw }
        Add-Failure 'SDK path/version' $_.Exception.Message
    }

    $packageOK = $false
    $packageRoot = Join-Path $runRoot 'package'
    try {
        $PackageZip = Resolve-Input $PackageZip 'Leaf'
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $zip = [IO.Compression.ZipFile]::OpenRead($PackageZip)
        try {
            $manifestEntry = $zip.GetEntry('package.json')
            if ($null -eq $manifestEntry) { throw 'ZIP is missing package.json.' }
            $reader = New-Object IO.StreamReader($manifestEntry.Open())
            try { $manifest = $reader.ReadToEnd() | ConvertFrom-Json } finally { $reader.Dispose() }
        } finally { $zip.Dispose() }
        if ($manifest.sourceCommit -ine $head) { throw "Package source commit $($manifest.sourceCommit) differs from $head." }
        if ($manifest.sourceDirty -ne $false -or $manifest.configuration -cne 'Release') {
            throw 'Package manifest must identify a clean Release source build.'
        }
        Write-RunLog "Package sourceCommit=$($manifest.sourceCommit) path=$PackageZip"
        [IO.Compression.ZipFile]::ExtractToDirectory($PackageZip, $packageRoot)
        $null = Resolve-Input (Join-Path $packageRoot 'bin\FusionHost.exe') 'Leaf'
        $packageOK = $true
    } catch { Add-Failure 'package source identity' $_.Exception.Message }

    $inventory = @()
    $ctestResult = $null
    $mirror = Join-Path $runRoot 'release'
    try {
        $BuildDir = Resolve-Input $BuildDir 'Container'
        $RuntimeRoot = Resolve-Input $RuntimeRoot 'Container'
        $VcpkgRoot = Resolve-Input $VcpkgRoot 'Container'
        $ctest = (Get-Command ctest.exe -CommandType Application).Source
        $version = Invoke-Child 'ctest-version' $ctest @('--version') $profiles.CTest
        Assert-ChildPassed $version 'ctest-version'
        Write-RunLog "CTest=$ctest $($version.Out.Trim())"
        $path = @((Join-Path $mirror 'bin'), (Join-Path $RuntimeRoot 'bin'), (Join-Path $VcpkgRoot 'installed\x64-windows\bin'))
        if ($sdkOK) { $path += Split-Path -Parent $DotnetExe }
        $environment.PATH = ($path + $env:PATH) -join ';'
        $discoverArgs = @('-C', 'Release', '--show-only=json-v1')
        $discovery = Invoke-Child 'ctest-discovery' $ctest (@('--test-dir', $BuildDir) + $discoverArgs) $profiles.CTest
        Assert-ChildPassed $discovery 'ctest-discovery'
        $inventory = @(($discovery.Out | ConvertFrom-Json).tests)
        if (!$inventory.Count) { throw 'CTest discovered zero registered tests.' }
        Set-Content -LiteralPath (Join-Path $runRoot 'ctest.json') -Value $discovery.Out -Encoding UTF8
        foreach ($test in $inventory) {
            foreach ($property in $test.properties | Where-Object { $_.name -in @('ENVIRONMENT', 'ENVIRONMENT_MODIFICATION') }) {
                foreach ($entry in @($property.value)) {
                    if (($entry -split '=', 2)[0] -in (@($contract.Fixtures.Values) + @($profiles.CTest.Keys))) {
                        throw "$($test.name) overrides the isolated CTest environment: $entry"
                    }
                }
            }
        }
        $null = New-Item -ItemType Directory -Path $mirror
        foreach ($piece in @('bin', 'data', 'lib')) {
            Copy-Item -LiteralPath (Join-Path $BuildDir $piece) -Destination $mirror -Recurse
        }
        $testFile = Get-Content -LiteralPath (Join-Path $BuildDir 'CTestTestfile.cmake') -Raw -Encoding UTF8
        $testFile = $testFile.Replace($BuildDir.Replace('\', '/'), $mirror.Replace('\', '/'))
        $testFile = $testFile.Replace($BuildDir.Replace('\', '\\'), $mirror.Replace('\', '\\'))
        [IO.File]::WriteAllText((Join-Path $mirror 'CTestTestfile.cmake'), $testFile)
        $relocated = Invoke-Child 'ctest-isolated-discovery' $ctest (@('--test-dir', $mirror) + $discoverArgs) $profiles.CTest
        Assert-ChildPassed $relocated 'ctest-isolated-discovery'
        $names = @(($relocated.Out | ConvertFrom-Json).tests).name
        if (($names -join ',') -cne ($inventory.name -join ',')) { throw 'CTest run-root inventory changed.' }
        if (!$packageOK) { throw 'The CTest Host package is unavailable.' }
        if ($TraditionalMatrix) {
            try {
                . (Join-Path $PSScriptRoot 'traditional.ps1')
                Test-TraditionalMatrix
            } catch { Add-Failure 'traditional' $_.Exception.Message }
        }
        $ctestResult = Invoke-WithHost 'CTest' $profiles.CTest $ctestPipe {
            Invoke-Child 'ctest' $ctest @('--test-dir', $mirror, '-C', 'Release', '--parallel', '1',
                '--output-on-failure', '--output-junit', (Join-Path $runRoot 'ctest.junit.xml')) $profiles.CTest
        }
    } catch { Add-Failure CTest $_.Exception.Message 'Not Run' }
    Read-CtestResults $inventory $ctestResult

    try {
        if (!$sdkOK) { throw 'SDK unavailable.' }
        if (!$packageOK) { throw 'The Core Host package is unavailable.' }
        $project = 'src/settings-winui3/FusionSettings.Core.Tests/FusionSettings.Core.Tests.csproj'
        # The existing Core conformance tests look above the assembly for the
        # native headers and TSF source. Stage the checkout's files in that
        # layout so the same source assertions run with out-of-tree artifacts.
        Copy-Item -LiteralPath (Join-Path $repo 'include') -Destination $runRoot -Recurse
        $sourceRoot = New-Item -ItemType Directory -Path (Join-Path $runRoot 'src')
        Copy-Item -LiteralPath (Join-Path $repo 'src\tsf') -Destination $sourceRoot.FullName -Recurse
        $snapshotSource = New-Item -ItemType Directory -Path (Join-Path $sourceRoot.FullName 'fcitx')
        Copy-Item -LiteralPath (Join-Path $repo 'src\fcitx\learned_snapshot.hpp') -Destination $snapshotSource.FullName
        $coreDll = Build-ManagedTarget 'core' $project 'FusionSettings.Core.Tests.dll' $profiles.Core
        $result = Invoke-WithHost 'Core' $profiles.Core $corePipe {
            Invoke-Child 'core' $DotnetExe @($coreDll, '--with-scel', $packageRoot, (Join-Path $mirror 'bin\stage4a.exe')) $profiles.Core -CheckSdk
        }
        Read-CoreResults $result
        $export = Invoke-WithHost 'Backup' $profiles.Backup $backupPipe {
            $typing = Invoke-Child 'backup-input' (Join-Path $mirror 'bin\stage4a.exe') @('live-backup') $profiles.Backup
            Assert-ChildPassed $typing 'backup-input'
            $privateHome = $profiles.Backup.USERPROFILE
            $sentinel = New-Item -ItemType Directory -Path (Join-Path $privateHome 'sentinel')
            $null = New-Item -ItemType Junction -Path (Join-Path $privateHome 'link') -Target $sentinel.FullName
            Invoke-Child 'backup-export' $DotnetExe @($coreDll, '--live-backup', $profiles.Backup.USERPROFILE) $profiles.Backup -CheckSdk
        }
        Assert-ChildPassed $export 'backup-export'
        if ($export.Out -notmatch '(?m)^PASS (\d+) checks\r?$') { throw 'Missing backup check count.' }
        $summary.Add("Live backup passed=$($Matches[1])/$($Matches[1])")

        $wordChecks = 0
        foreach ($step in @('add', 'change', 'remove', 'absent', 'restore', 'restored')) {
            $label = "words-$step"
            $pipe = New-PrivatePipe 'r87'
            $fusionBySuite[$label] = @{ $contract.Fixtures.CorePipe = $pipe }
            $check = {
                Invoke-Child "words-$step" $DotnetExe @($coreDll, '--words', $profiles.Words.USERPROFILE, $step) $profiles.Words -CheckSdk
            }
            # Restore with the previous disposable Host already stopped.
            $result = if ($step -eq 'restore') { & $check } else {
                Invoke-WithHost $label $profiles.Words $pipe $check
            }
            Assert-ChildPassed $result $label
            if ($result.Out -notmatch '(?m)^PASS (\d+) checks\r?$') { throw "Missing $label count." }
            $wordChecks += [int]$Matches[1]
        }
        $conf = Join-Path $profiles.Words.APPDATA 'Fcitx5\config\fcitx5\conf'
        $null = New-Item -ItemType Directory -Path $conf -Force
        Set-Content -LiteralPath (Join-Path $conf 'pinyin.conf') -Encoding Ascii -Value 'Prediction=True'
        $pipe = New-PrivatePipe 'r87'
        $fusionBySuite['words-input'] = @{ $contract.Fixtures.Stage4aPipe = $pipe }
        $prediction = Invoke-WithHost 'prediction' $profiles.Words $pipe {
            Invoke-Child 'words-input' (Join-Path $mirror 'bin\stage4a.exe') @('word-prediction') $profiles.Words
        }
        Assert-ChildPassed $prediction 'words-input'
        $summary.Add("Learned words passed=$wordChecks/$wordChecks prediction=1/1")
    } catch {
        if ($sdkMarkerFailure) { throw }
        Add-Failure Core $_.Exception.Message 'Not Run'
        $summary.Add('Core passed=unknown/unknown (Not Run)')
    }

    $packageSuites = @(
        @{ Name = 'package-guard'; Count = 30; Arguments = @() }
        @{ Name = 'registration-state'; Count = 161; Arguments = @() }
        @{ Name = 'installer-shell'; Count = 9; Arguments = @() }
        @{ Name = 'package-resources'; Count = 13; Arguments = @() }
        @{ Name = 'relocated-package'; Count = 2; Arguments = @() }
        @{ Name = 'uninstall-cleanup'; Count = 3; Arguments = @('-WorkRoot', $profiles.Package.USERPROFILE) }
    )
    foreach ($suite in $packageSuites) {
        $profile = $profiles.Package
        try {
            if ($suite.Name -eq 'package-resources') {
                if (!$sdkOK) { throw 'SDK unavailable.' }
                if (!$packageOK) { throw 'The package is unavailable.' }
                $publish = Resolve-Input $SettingsPublishDir 'Container'
                $pinnedManifest = Resolve-Input (Join-Path $UpstreamRoot 'fcitx5-chinese-addons\data-licenses\english\manifest.json') 'Leaf'
                $project = 'tools/package/catalog-check/CatalogCheck.csproj'
                $checker = Build-ManagedTarget 'catalog' $project 'CatalogCheck.dll' $profile
                $suite.Arguments = @('-CatalogDir', (Join-Path $packageRoot 'bin\settings\dictionary-catalog'),
                    '-PublishDir', $publish, '-WorkRoot', $profile.USERPROFILE, '-PackagedLexicon',
                    (Join-Path $packageRoot 'data\fcitx5\pinyin\english_lexicon.tsv'), '-PinnedEnglishManifest', $pinnedManifest,
                    '-CheckerPath', $checker, '-DotnetExe', $DotnetExe)
            } elseif ($suite.Name -eq 'relocated-package') {
                if (!$packageOK) { throw 'The package is unavailable.' }
                $profile = $profiles.Relocated
                $suite.Arguments = @('-PackageZip', $PackageZip, '-Stage4a', (Join-Path $mirror 'bin\stage4a.exe'),
                    '-EvidenceDir', (Join-Path $runRoot 'relocated-evidence'))
            }
            $script = Join-Path $repo "tools\package\tests\$($suite.Name).tests.ps1"
            $result = Invoke-Child $suite.Name $winPS ($powerShellArgs + @($script) + $suite.Arguments) $profile -CheckSdk:($suite.Name -eq 'package-resources')
            Read-PackageResults $suite.Name $result $suite.Count
        } catch {
            if ($sdkMarkerFailure) { throw }
            Add-Failure $suite.Name $_.Exception.Message 'Not Run'
            $summary.Add("$($suite.Name) Not Run")
        }
    }

    if ($FullKeyMatrix) {
        try {
            $profile = New-Profile 'full-key-matrix'
            $exe = Resolve-Input (Join-Path $mirror 'bin\key_matrix.exe') 'Leaf'
            $result = Invoke-Child 'full-key-matrix' $exe @($profile.USERPROFILE) $profile
            Assert-ChildPassed $result 'full-key-matrix'
            $summary.Add('full-key-matrix PASS')
        } catch { Add-Failure 'full-key-matrix' $_.Exception.Message }
    }
    if ($Soak) {
        try {
            $profile = New-Profile 'soak'
            $exe = Resolve-Input (Join-Path $mirror 'bin\soak.exe') 'Leaf'
            $result = Invoke-Child 'soak' $exe @('1', '4', $profile.USERPROFILE, (New-PrivatePipe 'soak')) $profile
            Assert-ChildPassed $result 'soak'
            $summary.Add('soak PASS')
        } catch { Add-Failure 'soak' $_.Exception.Message }
    }
    if ($RelocatedMatrix) {
        $matrix = @('Pinyin', 'Ziranma', 'MS', 'Ziguang', 'ABC', 'Zhongwenzhixing', 'PinyinJiajia', 'Xiaohe', 'GB Standard', 'Custom')
        foreach ($case in $matrix) {
            $label = 'relocated-' + $case.Replace(' ', '-')
            try {
                if (!$packageOK) { throw 'The package is unavailable.' }
                $profile = New-Profile $label
                $script = Join-Path $repo 'tools\package\tests\relocated-package.tests.ps1'
                $method = if ($case -eq 'Pinyin') { 'pinyin' } else { 'shuangpin' }
                $args = @($script, '-PackageZip', $PackageZip, '-Stage4a', (Join-Path $mirror 'bin\stage4a.exe'),
                    '-EvidenceDir', (Join-Path $runRoot "$label-evidence"), '-InputMethod', $method, '-ShuangpinProfile', $case)
                if ($case -eq 'Custom') {
                    $args += @('-CustomProfile', (Resolve-Input (Join-Path $UpstreamRoot 'fcitx5-chinese-addons\im\pinyin\sp.dat.example') 'Leaf'))
                }
                $result = Invoke-Child $label $winPS ($powerShellArgs + $args) $profile
                Read-PackageResults $label $result 2
            } catch { Add-Failure $label $_.Exception.Message 'Not Run' }
        }
    }
} catch {
    if (!$sdkMarkerFailure) { Add-Failure 'runner setup or evidence' $_.Exception.Message }
}

Write-RunLog '=== R68 summary ==='
foreach ($line in $summary) { Write-RunLog $line }
$sdkCheckStatus = if ($sdkMarkerFailure) { 'failed' } elseif ($sdkChecks) { 'passed' } else { 'Not Run' }
Write-RunLog "SDK isolation self-check $sdkCheckStatus (commands checked=$sdkChecks)"
Write-RunLog "Non-passing results=$($failures.Count)"
foreach ($line in $failures) { Write-RunLog $line }
Write-RunLog '=== End R68 summary ==='
if ($failures.Count) { exit 1 }
exit 0
