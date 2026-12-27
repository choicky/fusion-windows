using System;
using System.IO;
using System.Threading;
using Fusion.Settings.Client;
using Fusion.Settings.Model;

namespace Fusion.Settings.Backup;

// Never hold an engine-owned learned file open during a Windows replacement.
// The Host copies all three on its dispatcher before acknowledging the save.
internal sealed class LiveBackup(string root, string folder, string version, SettingsClient client)
{
    internal const string Backups = "fusion-settings/backups";
    internal const string Snapshot = "learned";

    internal BackupResult Export(string destination, Func<DictionaryNote[]> inventory)
    {
        try
        {
            if (RestoreJournal.IsPending(folder))
                return new(Outcome.Pending);
            Directory.CreateDirectory(folder);
            // Serialize Settings instances for the lifetime of the fixed snapshot.
            using var lease = new FileStream(PersonalFiles.CheckedPath(folder, "manual.lock"),
                FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None, 1, FileOptions.DeleteOnClose);
            string snapshot = PersonalFiles.CheckedPath(folder, Snapshot);
            if (Path.GetFullPath(destination).StartsWith(snapshot + Path.DirectorySeparatorChar,
                    StringComparison.OrdinalIgnoreCase))
                return new(Outcome.FileFailed);
            var saved = client.SavePersonalDataAsync(CancellationToken.None).GetAwaiter().GetResult();
            if (!saved.IsOk)
                return new(Outcome.SaveFailed, SaveStatus: saved.Status);
            try
            {
                var image = PersonalArchive.Capture(root, version, inventory(), snapshot: snapshot);
                if (!image.Files.ContainsKey(PersonalFiles.Dictionary) || !image.Files.ContainsKey(PersonalFiles.History))
                    throw new IOException();
                if (RestoreJournal.IsPending(folder))
                    return new(Outcome.Pending);
                image.Save(destination, replace: true);
                return new(Outcome.Done);
            }
            finally
            {
                // A sharing violation or an interrupted client leaves cleanup to
                // the next Host request. Never undo a successful publication.
                foreach (string name in PersonalFiles.Learned)
                {
                    try { File.Delete(PersonalFiles.Source(root, name, snapshot)); }
                    catch (Exception error) when (BackupOperation.FileFailure(error)) { }
                }
            }
        }
        catch (DamagedFileException error) { return new(Outcome.InvalidFile, FileKind: error.Kind); }
        catch (BackupLimitException) { return new(Outcome.TooLarge); }
        catch (Exception error) when (BackupOperation.FileFailure(error)) { return new(Outcome.FileFailed); }
    }
}
