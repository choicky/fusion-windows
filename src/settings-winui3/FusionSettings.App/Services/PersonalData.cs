using System;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Threading;
using Fusion.Settings.Backup;
using Fusion.Settings.Client;
using Fusion.Settings.Model;
using Fusion.Settings.Workspace;

namespace Fusion.Settings.App.Services;

// The private-pipe client never infers an installed profile, task or stop scope.
internal sealed class PersonalData
{
    private readonly string root;
    private readonly string backups;
    private readonly string version;
    private readonly DictionaryPageSession dictionaries;

    internal PersonalData(SettingsWorkspace workspace)
    {
        if (!workspace.IsProductionEndpoint)
            throw new InvalidOperationException();
        root = Path.Combine(Known(Environment.SpecialFolder.ApplicationData), "Fcitx5");
        backups = BackupFolder();
        version = BuildVersion.Read(AppContext.BaseDirectory, string.Empty);
        dictionaries = new(workspace.Endpoint, _ => { });
    }

    private static string Known(Environment.SpecialFolder folder)
    {
        string path = Environment.GetFolderPath(folder, Environment.SpecialFolderOption.DoNotVerify);
        return Path.IsPathFullyQualified(path) ? path : throw new IOException();
    }

    private static string BackupFolder() =>
        PersonalFiles.CheckedPath(Known(Environment.SpecialFolder.LocalApplicationData), LiveBackup.Backups);

    internal static bool Pending(SettingsWorkspace workspace) => workspace.IsProductionEndpoint &&
        RestoreJournal.IsPending(BackupFolder());

    internal bool CanKeep() =>
        new RestoreJournal(root, backups, version).CanKeep() &&
        dictionaries.Client.GetConfigAsync(SettingsWorkspace.PinyinUri, CancellationToken.None)
            .GetAwaiter().GetResult().IsOk;

    internal PersonalArchive Preview(string file, string? undoDigest)
    {
        using var stream = File.OpenRead(file);
        // Only the exact automatic copy from our last operation is eligible for raw undo.
        if (undoDigest != null && Convert.ToHexString(SHA256.HashData(stream)) != undoDigest)
            throw new InvalidDataException();
        return PersonalArchive.Read(stream, version, undo: undoDigest != null);
    }

    private string? VerifiedVersion(DictionaryEntry entry)
    {
        var catalog = entry.IsUser ? dictionaries.Catalog.Entries.FirstOrDefault(item =>
            entry.Name.Equals(item.Id, StringComparison.OrdinalIgnoreCase) && item.Size == entry.Size) : null;
        if (catalog == null)
            return null;
        string path = PersonalFiles.CheckedPath(root, "pinyin/dictionaries/" + catalog.Id + ".dict");
        if (!PersonalFiles.Exists(path))
            return null;
        using var file = File.OpenRead(path);
        return file.Length == catalog.Size && Convert.ToHexString(SHA256.HashData(file))
            .Equals(catalog.ArtifactHash, StringComparison.OrdinalIgnoreCase) ? dictionaries.ReleaseTag : null;
    }

    private DictionaryNote[] Inventory()
    {
        var reply = dictionaries.Client.ListDictionariesAsync(CancellationToken.None).GetAwaiter().GetResult();
        if (!reply.IsOk || reply.Value == null)
            throw new IOException();
        return reply.Value.Entries.Select(item => new DictionaryNote(item.Name, item.Enabled,
            VerifiedVersion(item))).ToArray();
    }

    internal string Missing(PersonalArchive image)
    {
        var installed = Inventory();
        var missing = image.Info.Dictionaries.Where(item =>
            !installed.Any(local => item.Name.Equals(local.Name, StringComparison.OrdinalIgnoreCase)));
        return string.Join("\n", missing.Select(item =>
            $"{item.Name}（{item.Version ?? "版本未知"}，{(item.Enabled ? "已启用" : "已停用")}） · " +
            (dictionaries.IsCatalogEntry(item.Name) ? "去词库页重新下载" : "从文件重新导入")));
    }

    internal BackupResult Run(bool recover, bool keep, string? destination, PersonalArchive? image, Groups groups,
        IProgress<RestoreStep> progress)
    {
        var client = new SettingsClient(dictionaries.Client.Endpoint, TimeSpan.FromSeconds(3));
        if (destination != null)
            return new LiveBackup(root, backups, version, client).Export(destination, Inventory);

        return BackupOperation.Exclusive(backups, () => Restore(client, recover, keep, image, groups, progress));
    }

    private BackupResult Restore(SettingsClient client, bool recover, bool keep, PersonalArchive? image, Groups groups,
        IProgress<RestoreStep> progress)
    {
        if (!keep)
            progress.Report(RestoreStep.Stopping);
        using var host = new InstalledBackupHost(client);
        var operation = new BackupOperation(root, backups, version, host, progress: progress);
        if (keep)
            return operation.Keep();
        if (recover)
            return operation.Recover();
        return operation.Restore(image!, groups, Inventory());
    }
}
