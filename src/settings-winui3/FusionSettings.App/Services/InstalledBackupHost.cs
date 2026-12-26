using System;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Threading;
using Fusion.Settings.Backup;
using Fusion.Settings.Client;
using Fusion.Settings.Workspace;

namespace Fusion.Settings.App.Services;

// Keep the same thread-affine restart mutex across all steps, including rollback.
// Only fixed commands cross stdin; no filenames, archive contents or user input.
internal sealed class InstalledBackupHost : IBackupHost, IDisposable
{
    private readonly Process worker;
    private readonly SettingsClient client;

    internal InstalledBackupHost(SettingsClient settings)
    {
        if (!settings.IsProductionEndpoint)
            throw new InvalidOperationException();
        client = settings;
        var start = new ProcessStartInfo(Path.Combine(Environment.SystemDirectory,
            @"WindowsPowerShell\v1.0\powershell.exe"))
        {
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardInput = true,
            RedirectStandardOutput = true,
            StandardInputEncoding = Encoding.ASCII,
            WorkingDirectory = DictionaryPageSession.PackageRoot,
        };
        start.ArgumentList.Add("-NoProfile");
        start.ArgumentList.Add("-NonInteractive");
        start.ArgumentList.Add("-ExecutionPolicy");
        start.ArgumentList.Add("Bypass");
        start.ArgumentList.Add("-EncodedCommand");
        start.ArgumentList.Add(Convert.ToBase64String(Encoding.Unicode.GetBytes(Control)));
        worker = Process.Start(start) ?? throw new InvalidOperationException();
    }

    private string? Exchange(string command)
    {
        try
        {
            worker.StandardInput.WriteLine(command);
            worker.StandardInput.Flush();
            return worker.StandardOutput.ReadLine();
        }
        catch (IOException) { return null; }
    }

    public bool Stop(bool allowAbsent) => Exchange(allowAbsent ? "recover" : "stop") == "stopped";

    public Startup Start()
    {
        string? status = Exchange("start");
        if (status != "started")
            return status == "failed" ? Startup.Failed : Startup.Unknown;
        var watch = Stopwatch.StartNew();
        do
        {
            var reply = client.GetConfigAsync(SettingsWorkspace.PinyinUri, CancellationToken.None)
                .GetAwaiter().GetResult();
            if (reply.IsOk)
                return Startup.Healthy;
            Thread.Sleep(250);
        } while (watch.Elapsed < TimeSpan.FromSeconds(25));
        return Startup.Failed;
    }

    public void Dispose()
    {
        try
        {
            worker.StandardInput.Close();
            worker.WaitForExit(5000);
        }
        finally { worker.Dispose(); }
    }

    // Use the installed helpers directly. restart-host.ps1 also has a force fallback,
    // so invoking the whole script here would be unsafe. EOF releases the marker on crash.
    private const string Control = """
        $ErrorActionPreference = 'Stop'
        . (Join-Path $PWD 'host-state.ps1')
        $exe = Join-Path $PWD 'bin\FusionHost.exe'
        $me = [Security.Principal.WindowsIdentity]::GetCurrent()
        $session = (Get-Process -Id $PID).SessionId
        $lock = [Threading.Mutex]::new($false, "Local\FusionHost-restart-$($me.User.Value)-$session")
        try { $held = $lock.WaitOne(0) } catch [Threading.AbandonedMutexException] { $held = $true }
        if (!$held) { exit 1 }

        function CheckedHosts {
            foreach ($item in @(Get-FusionHostState)) {
                if (!$item.User -or ($item.User -eq $me.Name -and $item.SessionId -ne $session)) {
                    throw 'Unknown or concurrent writer'
                }
                if ($item.SessionId -ne $session) { continue }
                if ($item.User -ne $me.Name -or $item.Path -ne $exe -or $item.Integrity -ne 'medium') {
                    throw 'Unexpected process'
                }
                $item
            }
        }
        function CheckTask {
            $task = Get-FusionScheduledTask
            if (!$task -or $task.Execute -ne $exe -or $task.Arguments -or
                $task.RunLevel -ne 'Limited' -or $task.UserId -notin @($me.Name,$me.User.Value)) {
                throw 'Unexpected task'
            }
            $task.State
        }
        function StopOrderly($recover) {
            $state = CheckTask
            $mine = @(CheckedHosts)
            if ($mine.Count -eq 0) {
                return ($recover -and $state -eq 'Ready' -and @(CheckedHosts).Count -eq 0)
            }
            if ($mine.Count -ne 1) { return $false }
            $process = Get-Process -Id $mine[0].Id
            $null = $process.Handle
            try {
                $stop = Stop-FusionHostOrderly -Pids @($mine[0].Id)
                if (!$stop.Found -or !$stop.Signalled -or !$stop.Exited -or !$process.HasExited) {
                    return $false
                }
                if (!$recover -and $process.ExitCode -ne 0) { return $false }
                for ($i=0; $i -lt 20; ++$i) {
                    if ((CheckTask) -eq 'Ready') { return (@(CheckedHosts).Count -eq 0) }
                    Start-Sleep -Milliseconds 200
                }
                return $false
            } finally { $process.Dispose() }
        }
        function StartTask {
            if ((CheckTask) -ne 'Ready' -or @(CheckedHosts).Count) { return 'unknown' }
            try { Start-ScheduledTask -TaskName FusionHost }
            catch { return 'failed' }
            $until = [DateTime]::UtcNow.AddSeconds(25)
            do {
                $mine = @(CheckedHosts)
                if ($mine.Count -eq 1) { return 'started' }
                Start-Sleep -Milliseconds 250
            } while ([DateTime]::UtcNow -lt $until)
            return 'unknown'
        }
        $marker = $null
        try {
            $null = CheckTask
            $before = [DateTime]::UtcNow.AddSeconds(-2)
            $marker = Start-FusionRestartMarker
            if ((Get-Item -LiteralPath $marker).LastWriteTimeUtc -lt $before) { throw 'Missing marker' }
            while ($null -ne ($command = [Console]::ReadLine())) {
                $reply = 'unknown'
                if ($command -eq 'start') {
                    $reply = StartTask
                } elseif ($command -in 'stop','recover') {
                    if (StopOrderly ($command -eq 'recover')) { $reply = 'stopped' }
                }
                [Console]::WriteLine($reply)
            }
        } finally {
            if ($marker) { Clear-FusionRestartMarker }
            $lock.ReleaseMutex()
            $lock.Dispose()
        }
        """;
}
