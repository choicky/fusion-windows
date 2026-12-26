using System;
using System.IO;
using System.Text.Json;

namespace Fusion.Settings.Backup;

internal enum Startup { Healthy, Failed, Unknown }

// The caller holds the restart mutex and marker throughout. A timed-out start is never
// evidence of absence. Stop(true) must verify absence even if the old PID has gone.
internal interface IBackupHost
{
    bool Stop(bool allowAbsent);
    Startup Start();
}

internal enum Outcome { Done, Pending, StopFailed, StartFailed, FileFailed, RolledBack }
internal sealed record BackupResult(Outcome Status, string? AutomaticCopy = null);

internal sealed class BackupOperation(string root, string folder, string version, IBackupHost host,
    Action<string>? checkpoint = null)
{
    private readonly RestoreJournal journal = new(root, folder, version, checkpoint);

    internal BackupResult Export(string path, DictionaryNote[] dictionaries)
    {
        if (journal.HasPending)
            return new(Outcome.Pending);
        if (!host.Stop(false))
            return new(Outcome.StopFailed);
        bool saved = false;
        Startup state;
        try
        {
            PersonalArchive.Capture(root, version, dictionaries).Save(path);
            saved = true;
        }
        catch (Exception error) when (FileFailure(error)) { }
        finally { state = host.Start(); }
        return new(state != Startup.Healthy ? Outcome.StartFailed : saved ? Outcome.Done : Outcome.FileFailed);
    }

    internal BackupResult Restore(PersonalArchive image, Groups groups, DictionaryNote[] dictionaries)
    {
        if (journal.HasPending)
            return new(Outcome.Pending);
        if (!host.Stop(false))
            return new(Outcome.StopFailed);
        string? automatic = null;
        bool starting = false;
        try
        {
            var before = PersonalArchive.Capture(root, version, dictionaries);
            automatic = journal.Begin(before, groups);
            journal.Replace(image, groups);
            starting = true;
            var state = host.Start();
            if (state == Startup.Unknown)
                return new(Outcome.Pending, automatic);
            if (state == Startup.Healthy)
            {
                journal.Complete();
                return new(Outcome.Done, automatic);
            }
        }
        catch (Exception error) when (FileFailure(error))
        {
            if (starting)
                return new(Outcome.Pending, automatic);
            if (!journal.HasPending)
                return new(host.Start() == Startup.Healthy ? Outcome.FileFailed : Outcome.StartFailed);
        }
        return Recover(starting, automatic);
    }

    internal BackupResult Recover() => Recover(true, null);

    private BackupResult Recover(bool needStop, string? automatic)
    {
        if (!journal.HasPending)
            return new(Outcome.FileFailed);
        if (needStop && !host.Stop(true))
            return new(Outcome.Pending, automatic);
        try
        {
            journal.Undo();
        }
        catch (Exception error) when (FileFailure(error))
        {
            // Never launch the engine on a partially rolled-back group.
            return new(Outcome.Pending, automatic);
        }
        if (host.Start() != Startup.Healthy)
            return new(Outcome.Pending, automatic);
        journal.Complete();
        return new(Outcome.RolledBack, automatic);
    }

    private static bool FileFailure(Exception error) => error is IOException or UnauthorizedAccessException
        or InvalidDataException or ArgumentException or JsonException or NotSupportedException
        or InvalidOperationException or FormatException;
}
