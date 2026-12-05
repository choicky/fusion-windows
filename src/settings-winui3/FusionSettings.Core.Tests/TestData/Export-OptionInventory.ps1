param(
    [Parameter(Mandatory)][string]$PackageDir,
    [Parameter(Mandatory)][string]$ScratchDir
)
$ErrorActionPreference = 'Stop'
$PackageDir = (Resolve-Path -LiteralPath $PackageDir).ProviderPath
$testProject = Split-Path -Parent $PSScriptRoot
$destination = Join-Path $PSScriptRoot 'settings-option-inventory.tsv'
$profile = Join-Path $ScratchDir ('r65-schema-' + [Guid]::NewGuid().ToString('N'))
$endpoint = Split-Path -Leaf $profile
$local = Join-Path $profile 'Local'
$roaming = Join-Path $profile 'Roaming'
$temp = Join-Path $profile 'Temp'
New-Item -ItemType Directory -Force $local,$roaming,$temp | Out-Null
$info = New-Object Diagnostics.ProcessStartInfo
$info.FileName = Join-Path $PackageDir 'bin\FusionHost.exe'
$info.WorkingDirectory = $profile
$info.Arguments = '--pipe-name \\.\pipe\' + $endpoint + ' --stop-event-scope ' + $endpoint
$info.UseShellExecute = $false
$info.EnvironmentVariables['FUSION_FCITX_SKIP_USER_PATH'] = '1'
$info.EnvironmentVariables['USERPROFILE'] = $profile
$info.EnvironmentVariables['LOCALAPPDATA'] = $local
$info.EnvironmentVariables['APPDATA'] = $roaming
$info.EnvironmentVariables['TEMP'] = $temp
$info.EnvironmentVariables['TMP'] = $temp
$hostProcess = [Diagnostics.Process]::Start($info)
try {
    $ready = $false
    for ($attempt = 0; $attempt -lt 120 -and !$hostProcess.HasExited; $attempt++) {
        $pipe = New-Object IO.Pipes.NamedPipeClientStream('.', $endpoint, [IO.Pipes.PipeDirection]::InOut)
        try {
            $pipe.Connect(250)
            $ready = $true
            break
        } catch [TimeoutException] {
        } finally {
            $pipe.Dispose()
        }
    }
    if (!$ready) { throw 'The isolated package Host did not start.' }
    $original = $env:FUSION_SETTINGS_TEST_PIPE
    try {
        $env:FUSION_SETTINGS_TEST_PIPE = $endpoint
        & dotnet run --project $testProject -c Release -- --export-option-inventory $destination
        if ($LASTEXITCODE -ne 0) { throw 'Could not export the option inventory.' }
    } finally {
        $env:FUSION_SETTINGS_TEST_PIPE = $original
    }
} finally {
    try {
        if (!$hostProcess.HasExited) {
            $stop = [Threading.EventWaitHandle]::OpenExisting(('Local\FusionHost-stop-' + $endpoint))
            try { [void]$stop.Set() } finally { $stop.Dispose() }
            if (!$hostProcess.WaitForExit(10000)) { throw 'The isolated Host did not stop cleanly.' }
        }
    } finally {
        $hostProcess.Dispose()
    }
}
