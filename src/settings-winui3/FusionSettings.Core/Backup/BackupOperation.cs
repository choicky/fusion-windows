using System;
using System.IO;
using System.Text.Json;
using Fusion.Settings.Model;

namespace Fusion.Settings.Backup;

internal enum Startup { Healthy, AlreadyRunning, Failed, Unknown }

// The caller holds the restart mutex and marker throughout. A timed-out start is never
// evidence of absence. Stop(true) must verify absence even if the old PID has gone.
internal interface IBackupHost
{
    bool Stop(bool allowAbsent);
    Startup Start();
    bool Healthy();
}

internal enum RestoreStep { Stopping, Saving, Replacing, Starting }

internal enum Outcome
{
    Done, Pending, PendingStopped, StopFailedRunning, StopFailedRestarted, StopFailedStopped,
    StartFailed, FileFailed, RolledBack, TooLarge, InvalidFile, Kept, SaveFailed, InUse,
}

internal sealed record BackupResult(Outcome Status, string? AutomaticCopy = null,
    string? FileKind = null, string? UndoDigest = null, SettingsStatus? SaveStatus = null);

internal sealed class BackupOperation(string root, string folder, string version, IBackupHost host,
    Action<string>? checkpoint = null, IProgress<RestoreStep>? progress = null)
{
    private readonly RestoreJournal journal = new(root, folder, version, checkpoint);

    // Hold one lease across snapshot, inventory and publication, or across
    // the entire lifecycle worker. A restore can create and clear its journal
    // between two reads, so checking for a pending journal alone is insufficient.
    internal static BackupResult Exclusive(string folder, Func<BackupResult> operation)
    {
        FileStream lease;
        try
        {
            Directory.CreateDirectory(folder);
            lease = new FileStream(PersonalFiles.CheckedPath(folder, "manual.lock"),
                FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None, 1, FileOptions.DeleteOnClose);
        }
        catch (IOException error) when ((error.HResult & 0xffff) == 32) { return new(Outcome.InUse); }
        catch (Exception error) when (FileFailure(error)) { return new(Outcome.FileFailed); }
        using (lease)
            return operation();
    }

    internal bool CanKeep() => journal.CanKeep() && host.Healthy();

    internal BackupResult Keep()
    {
        if (!CanKeep())
            return new(Outcome.Pending);
        journal.Complete();
        return new(Outcome.Kept);
    }

    // Failure can mean the process exited late or with a nonzero code. Always ask
    // the guarded task start, which leaves a running process alone.
    private BackupResult StopFailed(bool pending)
    {
        var state = host.Start();
        if (pending)
            return new(state is Startup.Healthy or Startup.AlreadyRunning ? Outcome.Pending : Outcome.PendingStopped);
        return new(state switch
        {
            Startup.AlreadyRunning => Outcome.StopFailedRunning,
            Startup.Healthy => Outcome.StopFailedRestarted,
            _ => Outcome.StopFailedStopped,
        });
    }

    internal BackupResult Restore(PersonalArchive image, Groups groups, DictionaryNote[] dictionaries)
    {
        if (journal.HasPending)
            return new(Outcome.Pending);
        progress?.Report(RestoreStep.Stopping);
        if (!host.Stop(false))
            return StopFailed(false);
        string? automatic = null;
        bool starting = false;
        try
        {
            progress?.Report(RestoreStep.Saving);
            var before = PersonalArchive.Capture(root, version, dictionaries, undo: true);
            automatic = journal.Begin(before, groups, out string hash);
            progress?.Report(RestoreStep.Replacing);
            journal.Replace(image, groups);
            progress?.Report(RestoreStep.Starting);
            starting = true;
            var state = host.Start();
            if (state == Startup.Unknown)
            {
                journal.MarkUnknown(groups);
                return new(Outcome.Pending, automatic);
            }
            if (state is Startup.Healthy or Startup.AlreadyRunning)
            {
                journal.Complete();
                return new(Outcome.Done, automatic, UndoDigest: hash);
            }
        }
        catch (Exception error) when (FileFailure(error))
        {
            if (starting)
                return new(Outcome.Pending, automatic);
            if (!journal.HasPending)
                return new(host.Start() is not (Startup.Healthy or Startup.AlreadyRunning) ? Outcome.StartFailed :
                    error is BackupLimitException ? Outcome.TooLarge : Outcome.FileFailed);
        }
        return Recover(starting, automatic);
    }

    internal BackupResult Recover() => Recover(true, null);

    private BackupResult Recover(bool needStop, string? automatic)
    {
        if (!journal.HasPending)
            return new(Outcome.FileFailed);
        if (needStop && !host.Stop(true))
            return StopFailed(true);
        try
        {
            journal.Undo();
        }
        catch (Exception error) when (FileFailure(error))
        {
            // Never launch the engine on a partially rolled-back group.
            return new(Outcome.PendingStopped, automatic);
        }
        if (host.Start() is not (Startup.Healthy or Startup.AlreadyRunning))
            return new(Outcome.PendingStopped, automatic);
        journal.Complete();
        return new(Outcome.RolledBack, automatic);
    }

    internal static bool FileFailure(Exception error) => error is IOException or UnauthorizedAccessException
        or InvalidDataException or ArgumentException or JsonException or NotSupportedException
        or InvalidOperationException or FormatException;
}
