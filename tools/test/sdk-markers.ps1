# Read persistent SDK side effects without modifying the environment or stores.
function Get-SdkPersistentState {
    $localhost = foreach ($store in @('My', 'Root')) {
        Get-ChildItem -LiteralPath "Cert:\CurrentUser\$store" -ErrorAction Stop |
            Where-Object { $_.Subject -match '(?:^|,\s*)CN=localhost(?:,|$)' } |
            ForEach-Object { "$store\$($_.Thumbprint)" }
    }
    # Inspect metadata only. Existing SDK files belong to the owner.
    $realCliHome = Join-Path ([Environment]::GetFolderPath('UserProfile')) '.dotnet'
    $cliEntries = if (Test-Path -LiteralPath $realCliHome) {
        Get-ChildItem -LiteralPath $realCliHome -Force | ForEach-Object {
            $length = if (!$_.PSIsContainer) { $_.Length }
            "$($_.Name)|$($_.LastWriteTimeUtc.Ticks)|$length"
        }
    }
    [pscustomobject]@{
        Localhost = (($localhost | Sort-Object) -join "`n")
        UserPath = [Environment]::GetEnvironmentVariable('Path', 'User')
        MachinePath = [Environment]::GetEnvironmentVariable('Path', 'Machine')
        CliEntries = (($cliEntries | Sort-Object) -join "`n")
    }
}

# Expected: the .dotnet directory and the ordinary first-use sentinel.
# A marker is evidence of a side effect. Its absence does not trace network traffic.
function Assert-SdkIsolationMarkers([hashtable]$Environment, $Before, [string]$SdkVersion) {
    $after = Get-SdkPersistentState
    if ($after.Localhost -cne $Before.Localhost) { throw 'The persistent CurrentUser localhost certificate listing changed.' }
    if ($after.UserPath -cne $Before.UserPath -or $after.MachinePath -cne $Before.MachinePath) {
        throw 'The persistent user or machine PATH changed.'
    }
    if ($after.CliEntries -cne $Before.CliEntries) { throw 'Metadata in the real user .dotnet directory changed.' }

    $cliHome = $Environment.DOTNET_CLI_HOME
    $expectedSentinel = ".dotnet\$SdkVersion.dotnetFirstUseSentinel"
    $unexpected = @(foreach ($entry in Get-ChildItem -LiteralPath $cliHome -Recurse -Force) {
        $name = $entry.FullName.Substring($cliHome.Length + 1)
        if (($entry.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
            !($entry.PSIsContainer -and $name -ceq '.dotnet') -and
            !(!$entry.PSIsContainer -and $name -ceq $expectedSentinel)) {
            $name
        }
    })
    if ($unexpected.Count) { throw "Unexpected CLI home markers: $($unexpected -join ', ')." }
    if (Test-Path -LiteralPath $Environment.DOTNET_HOST_TRACEFILE) { throw 'Unexpected native .NET host trace file.' }
    $httpFile = Get-ChildItem -LiteralPath $Environment.NUGET_HTTP_CACHE_PATH -Recurse -Force -File | Select-Object -First 1
    if ($httpFile) { throw "Unexpected NuGet HTTP cache file: $($httpFile.Name)." }
}
