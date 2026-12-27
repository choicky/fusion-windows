#Requires -Version 5.1
# See src/settings-winui3/README.md for the disposable fault-injected publish.
param(
    [Parameter(Mandatory)][string]$SettingsExe,
    [Parameter(Mandatory)][ValidatePattern('^fusion-import-test-[a-f0-9]{32}$')][string]$PipeName,
    [Parameter(Mandatory)][string]$RunRoot
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
$root = (Resolve-Path -LiteralPath $RunRoot).Path
& "$PSScriptRoot\known-folders.ps1" -RunRoot $root
$local = New-Item -ItemType Directory -Path (Join-Path $root ([guid]::NewGuid().ToString('N')))
$trace = Join-Path $local.FullName 'fusion-settings\trace.log'
$previous = Join-Path $local.FullName 'fusion-settings\trace.previous.log'

function Wait-ForControl([string]$Name) {
    $condition = New-Object Windows.Automation.PropertyCondition(
        [Windows.Automation.AutomationElement]::NameProperty, $Name)
    $deadline = [DateTime]::UtcNow.AddSeconds(25)
    do {
        Start-Sleep -Milliseconds 150
        $app.Refresh()
        if ($app.HasExited) { throw 'Settings exited' }
        if ($app.MainWindowHandle -eq [IntPtr]::Zero) { continue }
        $window = [Windows.Automation.AutomationElement]::FromHandle($app.MainWindowHandle)
        if ($window.Current.ProcessId -ne $app.Id) { throw 'Unexpected window owner' }
        $item = $window.FindFirst([Windows.Automation.TreeScope]::Descendants, $condition)
        if ($item -and $item.Current.IsEnabled) { return $item }
    } while ([DateTime]::UtcNow -lt $deadline)
    throw "Missing enabled control: $Name"
}

function Invoke-Button([string]$Name) {
    (Wait-ForControl $Name).GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
}

$original = $env:LOCALAPPDATA
try {
    $env:LOCALAPPDATA = $local.FullName
    foreach ($run in 1..3) {
        $app = Start-Process -FilePath $SettingsExe -ArgumentList '--pipe-name', $PipeName -PassThru
        try {
            (Wait-ForControl '词库').GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Select()
            $null = Wait-ForControl '导入本机拼音词库'
            if ($run -gt 1 -and [IO.File]::ReadAllText($previous) -cne $last) { throw 'Previous trace differs' }
            if ($run -eq 1) {
                Invoke-Button '导入本机拼音词库'
                $null = Wait-ForControl '操作时出错了。请点“重新加载”查看词库的实际状态。'
                $null = Wait-ForControl '导入本机拼音词库'
                Invoke-Button '重新加载'
                $null = Wait-ForControl '已重新加载词库。'
                $null = Wait-ForControl '导入本机拼音词库'
            }
        } finally {
            if (!$app.HasExited) {
                $null = $app.CloseMainWindow()
                if (!$app.WaitForExit(10000)) { throw 'Settings did not close' }
            }
        }
        $last = [IO.File]::ReadAllText($trace)
        if ($last.Contains('private-fixture-path') -or $last.Contains('UNHANDLED')) { throw 'Unsafe trace' }
        if ($run -eq 1) {
            if ([regex]::Matches($last, 'System\.InvalidOperationException HResult=0x80131509').Count -ne 1 -or
                !$last.Contains('ImportAsync')) { throw 'Missing or repeated diagnostic' }
        } elseif ($last.Contains('dictionary operation')) { throw 'Stale failure' }
    }
    if (@(Get-ChildItem (Split-Path $trace) -Filter 'trace*.log').Count -ne 2) { throw 'Trace count' }
    'PASS dictionary failure, reload, private diagnostics and two consecutive rotations'
} finally {
    $env:LOCALAPPDATA = $original
}

