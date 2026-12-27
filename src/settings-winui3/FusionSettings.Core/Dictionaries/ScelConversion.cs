using System;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Threading;
using System.Threading.Tasks;

namespace Fusion.Settings.Dictionaries;

public enum ScelStatus { Converted, Failed, LimitExceeded, Cancelled }

/// <summary>One conversion of a local SCEL file. Keep the result alive through the
/// overwrite prompt and import. Dispose it to remove both private copies.</summary>
public sealed class ScelConversion : IDisposable
{
    private const string Input = "input.scel";
    private const string Output = "output.tmp";
    private readonly string executable;
    internal string Folder { get; }
    internal long SourceLimit { get; init; } = 32L << 20;
    internal long OutputLimit { get; init; } = 64L << 20;
    internal TimeSpan TimeLimit { get; init; } = TimeSpan.FromSeconds(45);
    private const string Active = ".active";
    private const string Pending = ".cleanup";
    private FileStream? lease;
    private bool started;

    public ScelConversion(string packageRoot, string cacheRoot)
    {
        executable = Path.GetFullPath(Path.Combine(packageRoot, "bin", "scel2org5.exe"));
        Folder = Path.Combine(cacheRoot, "scel-" + Guid.NewGuid().ToString("N"));
    }

    /// <summary>Only set on success. The name preserves the source stem for Host validation.</summary>
    public string? TextPath { get; private set; }

    public async Task<ScelStatus> ConvertAsync(string source, CancellationToken cancellation)
    {
        if (started)
            throw new InvalidOperationException("Each conversion needs its own folder.");
        started = true;
        try
        {
            return await Task.Run(() => ConvertFileAsync(source, cancellation), cancellation).ConfigureAwait(false);
        }
        catch (OperationCanceledException) { return ScelStatus.Cancelled; }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or Win32Exception
            or ArgumentException or InvalidOperationException or NotSupportedException)
        {
            return ScelStatus.Failed;
        }
        finally
        {
            if (TextPath is null)
                Dispose();
        }
    }

    private async Task<ScelStatus> ConvertFileAsync(string source, CancellationToken cancellation)
    {
        string stem = Path.GetFileNameWithoutExtension(source);
        if (stem.Length == 0 || !File.Exists(executable))
            return ScelStatus.Failed;
        RemoveOldFolders(Path.GetDirectoryName(Folder)!);
        Directory.CreateDirectory(Folder);
        // The overwrite prompt has no time limit. Keep a live marker until disposal,
        // including across Settings processes. Windows removes it on process exit.
        lease = new FileStream(Path.Combine(Folder, Active), FileMode.CreateNew,
            FileAccess.Write, FileShare.None, 1, FileOptions.DeleteOnClose);
        using (var input = new FileStream(source, FileMode.Open, FileAccess.Read, FileShare.Read))
        {
            if (input.Length > SourceLimit)
                return ScelStatus.LimitExceeded;
            using var copy = new FileStream(Path.Combine(Folder, Input), FileMode.CreateNew, FileAccess.Write);
            await input.CopyToAsync(copy, cancellation).ConfigureAwait(false);
        }

        cancellation.ThrowIfCancellationRequested();
        var info = new ProcessStartInfo(executable)
        {
            WorkingDirectory = Folder,
            ArgumentList = { "-o", Output, Input },
            CreateNoWindow = true,
            UseShellExecute = false,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
        };
        var output = new FileInfo(Path.Combine(Folder, Output));
        using var child = Process.Start(info);
        if (child is null)
            return ScelStatus.Failed;
        try
        {
            // Both streams can contain private descriptions or entries. Never decode or log them.
            var stdout = child.StandardOutput.BaseStream.CopyToAsync(Stream.Null, CancellationToken.None);
            var stderr = child.StandardError.BaseStream.CopyToAsync(Stream.Null, CancellationToken.None);
            var clock = Stopwatch.StartNew();
            while (!child.WaitForExit(20))
            {
                cancellation.ThrowIfCancellationRequested();
                output.Refresh();
                if (clock.Elapsed >= TimeLimit || (output.Exists && output.Length > OutputLimit))
                    return ScelStatus.LimitExceeded;
            }
            await Task.WhenAll(stdout, stderr).ConfigureAwait(false);
            cancellation.ThrowIfCancellationRequested();
            output.Refresh();
            if (clock.Elapsed >= TimeLimit || (output.Exists && output.Length > OutputLimit))
                return ScelStatus.LimitExceeded;
            if (child.ExitCode != 0 || !output.Exists || output.Length == 0)
                return ScelStatus.Failed;
            string text = Path.Combine(Folder, stem + ".txt");
            output.MoveTo(text);
            TextPath = text;
            return ScelStatus.Converted;
        }
        finally
        {
            if (!child.HasExited)
            {
                try { child.Kill(); }
                catch (InvalidOperationException) { } // exited between the check and Kill
                child.WaitForExit();
            }
        }
    }

    private static bool CleanupFailure(Exception ex) =>
        ex is IOException or UnauthorizedAccessException or System.Security.SecurityException;

    private static void RemoveOldFolders(string cache)
    {
        try
        {
            var root = new DirectoryInfo(cache);
            if (!root.Exists || root.Attributes.HasFlag(FileAttributes.ReparsePoint))
                return;
            var cutoff = DateTime.UtcNow.AddHours(-1);
            foreach (var dir in root.EnumerateDirectories("scel-*", SearchOption.TopDirectoryOnly))
            {
                try
                {
                    if (!dir.Name.StartsWith("scel-", StringComparison.Ordinal) ||
                        !Guid.TryParseExact(dir.Name.AsSpan(5), "N", out var id) ||
                        dir.Name != "scel-" + id.ToString("N") ||
                        dir.Attributes.HasFlag(FileAttributes.ReparsePoint))
                        continue;
                    // Never descend into subdirectories or follow a reparse point.
                    var files = dir.GetFileSystemInfos();
                    if (Array.Exists(files, file => file.Name == Active ||
                        (file.Attributes & (FileAttributes.Directory | FileAttributes.ReparsePoint)) != 0))
                        continue;
                    if (dir.CreationTimeUtc > cutoff && !Array.Exists(files, file => file.Name == Pending))
                        continue;
                    foreach (var file in files)
                        file.Delete();
                    dir.Delete();
                }
                catch (Exception ex) when (CleanupFailure(ex)) { }
            }
        }
        catch (Exception ex) when (CleanupFailure(ex)) { }
    }

    public void Dispose()
    {
        // A scanner may briefly deny deletion. Cleanup must never replace an import result.
        try { lease?.Dispose(); }
        catch (Exception ex) when (CleanupFailure(ex)) { }
        lease = null;
        for (int attempt = 0; attempt < 3; attempt++)
        {
            try
            {
                if (Directory.Exists(Folder))
                    Directory.Delete(Folder, recursive: true);
                return;
            }
            catch (Exception ex) when (CleanupFailure(ex))
            {
                if (attempt < 2)
                    Thread.Sleep(15);
            }
        }
        // Retry known leftovers immediately next time. Unmarked crash debris ages first.
        try
        {
            if (!File.GetAttributes(Folder).HasFlag(FileAttributes.ReparsePoint))
                File.Open(Path.Combine(Folder, Pending), FileMode.CreateNew).Dispose();
        }
        catch (Exception ex) when (CleanupFailure(ex)) { }
    }
}
