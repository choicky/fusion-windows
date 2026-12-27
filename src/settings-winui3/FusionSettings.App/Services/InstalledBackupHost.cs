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
    private Process worker;
    private readonly ProcessStartInfo start;
    private readonly SettingsClient client;

    internal InstalledBackupHost(SettingsClient settings)
    {
        if (!settings.IsProductionEndpoint)
            throw new InvalidOperationException();
        client = settings;
        start = new ProcessStartInfo(Path.Combine(Environment.SystemDirectory,
            @"WindowsPowerShell\v1.0\powershell.exe"))
        {
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardInput = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            StandardInputEncoding = Encoding.ASCII,
            WorkingDirectory = DictionaryPageSession.PackageRoot,
        };
        start.ArgumentList.Add("-NoProfile");
        start.ArgumentList.Add("-NonInteractive");
        start.ArgumentList.Add("-ExecutionPolicy");
        start.ArgumentList.Add("Bypass");
        start.ArgumentList.Add("-EncodedCommand");
        start.ArgumentList.Add(Convert.ToBase64String(Encoding.Unicode.GetBytes(Control)));
        worker = Launch();
    }

    private Process Launch()
    {
        var process = Process.Start(start) ?? throw new InvalidOperationException();
        // Drain PowerShell diagnostics without forwarding account information to logs.
        process.BeginErrorReadLine();
        return process;
    }

    private string? Exchange(string command)
    {
        try
        {
            worker.StandardInput.WriteLine(command);
            worker.StandardInput.Flush();
            return worker.StandardOutput.ReadLine();
        }
        catch (Exception ex) when (ex is IOException or InvalidOperationException) { return null; }
    }

    public bool Stop(bool allowAbsent) => Exchange(allowAbsent ? "recover" : "stop") == "stopped";

    public Startup Start()
    {
        string? status = Exchange("start");
        if (status == null && worker.WaitForExit(5000))
        {
            // A helper can exit after signalling stop. Only retry the guarded start;
            // never send a second stop or infer absence from a broken channel.
            try
            {
                var next = Launch();
                worker.Dispose();
                worker = next;
                status = Exchange("start");
            }
            catch (System.ComponentModel.Win32Exception) { return Startup.Unknown; }
        }
        if (status is not ("started" or "running"))
            return status == "failed" ? Startup.Failed : Startup.Unknown;
        var watch = Stopwatch.StartNew();
        do
        {
            if (Healthy())
                return status == "running" ? Startup.AlreadyRunning : Startup.Healthy;
            if (status == "running")
            {
                // A slow orderly exit may complete just after the original deadline.
                status = Exchange("start");
                if (status is not ("running" or "started"))
                    return Startup.Unknown;
            }
            // Private start plus health took 145–175 ms. Poll within that window.
            Thread.Sleep(100);
        } while (watch.Elapsed < TimeSpan.FromSeconds(25));
        return Startup.Failed;
    }

    public bool Healthy() => Exchange("check") == "running" &&
        client.GetConfigAsync(SettingsWorkspace.PinyinUri, CancellationToken.None).GetAwaiter().GetResult().IsOk;

    public void Dispose()
    {
        try
        {
            try { worker.StandardInput.Close(); }
            catch (IOException) { /* worker already exited */ }
            worker.WaitForExit(5000);
        }
        finally { worker.Dispose(); }
    }

    // Use the installed helpers directly. restart-host.ps1 also has a force fallback,
    // so invoking the whole script here would be unsafe. EOF releases the marker on crash.
    private const string Control = """
        $ErrorActionPreference = 'Stop'
        $ProgressPreference = 'SilentlyContinue'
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
        function TaskOwnerMatches([string]$account) {
            if (!$account) { return $false }
            try {
                $sid = if ($account -match '^S-\d-') {
                    [Security.Principal.SecurityIdentifier]::new($account)
                } else {
                    [Security.Principal.NTAccount]::new($account).Translate([Security.Principal.SecurityIdentifier])
                }
                return $me.User.Equals($sid)
            } catch { return $false }
        }
        function CheckTask {
            $task = Get-FusionScheduledTask
            if (!$task -or $task.Execute -notin @($exe, ('"' + $exe + '"')) -or $task.Arguments -or
                $task.RunLevel -ne 'Limited' -or !(TaskOwnerMatches $task.UserId)) {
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
            $pollMs = 100 # Same cadence as orderly process exit.
            $until = [DateTime]::UtcNow.AddSeconds(10)
            do {
                $state = CheckTask
                $mine = @(CheckedHosts)
                if ($mine.Count -eq 1) { return 'running' }
                if ($mine.Count -gt 1) { return 'unknown' }
                if ($state -eq 'Ready') { break }
                Start-Sleep -Milliseconds $pollMs
            } while ([DateTime]::UtcNow -lt $until)
            if ($state -ne 'Ready') { return 'failed' }
            try { Start-ScheduledTask -TaskName FusionHost }
            catch { return 'failed' }
            $until = [DateTime]::UtcNow.AddSeconds(25)
            do {
                $mine = @(CheckedHosts)
                if ($mine.Count -eq 1) { return 'started' }
                Start-Sleep -Milliseconds $pollMs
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
                } elseif ($command -eq 'check') {
                    if (@(CheckedHosts).Count -eq 1) { $reply = 'running' }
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
