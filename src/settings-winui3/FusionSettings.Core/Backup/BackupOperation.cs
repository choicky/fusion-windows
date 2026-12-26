using System;
using System.IO;
using System.Text.Json;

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

internal enum Outcome
{
    Done, Pending, PendingStopped, StopFailedRunning, StopFailedRestarted, StopFailedStopped,
    StartFailed, FileFailed, RolledBack, TooLarge, InvalidFile, Kept,
}

internal sealed record BackupResult(Outcome Status, string? AutomaticCopy = null,
    string? FileKind = null, string? UndoDigest = null);

internal sealed class BackupOperation(string root, string folder, string version, IBackupHost host,
    Action<string>? checkpoint = null)
{
    private readonly RestoreJournal journal = new(root, folder, version, checkpoint);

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

    internal BackupResult Export(string path, DictionaryNote[] dictionaries)
    {
        if (journal.HasPending)
            return new(Outcome.Pending);
        if (!host.Stop(false))
            return StopFailed(false);
        BackupResult result;
        Startup state;
        try
        {
            PersonalArchive.Capture(root, version, dictionaries).Save(path);
            result = new(Outcome.Done);
        }
        catch (DamagedFileException error) { result = new(Outcome.InvalidFile, FileKind: error.Kind); }
        catch (BackupLimitException) { result = new(Outcome.TooLarge); }
        catch (Exception error) when (FileFailure(error)) { result = new(Outcome.FileFailed); }
        finally { state = host.Start(); }
        return state is Startup.Healthy or Startup.AlreadyRunning ? result : new(Outcome.StartFailed);
    }

    internal BackupResult Restore(PersonalArchive image, Groups groups, DictionaryNote[] dictionaries)
    {
        if (journal.HasPending)
            return new(Outcome.Pending);
        if (!host.Stop(false))
            return StopFailed(false);
        string? automatic = null;
        bool starting = false;
        try
        {
            var before = PersonalArchive.Capture(root, version, dictionaries, undo: true);
            automatic = journal.Begin(before, groups, out string hash);
            journal.Replace(image, groups);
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

    private static bool FileFailure(Exception error) => error is IOException or UnauthorizedAccessException
        or InvalidDataException or ArgumentException or JsonException or NotSupportedException
        or InvalidOperationException or FormatException;
}
