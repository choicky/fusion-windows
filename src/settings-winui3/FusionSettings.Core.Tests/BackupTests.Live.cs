using System;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Fusion.Settings.Backup;
using Fusion.Settings.Client;
using Fusion.Settings.Ipc;
using Fusion.Settings.Model;
using Fusion.Settings.Workspace;
using PipeHost = Fusion.Settings.Tests.FakeHost;
using static Fusion.Settings.Tests.Harness;

namespace Fusion.Settings.Tests;

internal static partial class BackupTests
{
    internal static async Task LiveTestsAsync()
    {
        Section("Manual backup without lifecycle control");
        var workspace = new SettingsWorkspace(PipeHost.UniqueName());
        await workspace.RunBackupAsync(() =>
        {
            workspace.Report("restore phase");
            Check(workspace.IsBusy && workspace.StatusLineNotice == "restore phase",
                "restore progress takes precedence over generic busy text");
            return new BackupResult(Outcome.Done);
        });
        string temp = Directory.CreateTempSubdirectory("fusion-live-").FullName;
        try
        {
            string root = Path.Combine(temp, "user");
            var baseline = Seed(root);
            string file = Path.Combine(temp, "previous.zip");
            File.WriteAllText(file, "previous");
            BackupResult Run(string endpoint) =>
                new LiveBackup(root, Path.Combine(temp, "undo"), Version,
                    new SettingsClient(endpoint, TimeSpan.FromSeconds(2))).Export(file, () => Catalog);
            void Refused(string endpoint, SettingsStatus expected)
            {
                var result = Run(endpoint);
                Check(result.Status == Outcome.SaveFailed && result.SaveStatus == expected &&
                    File.ReadAllText(file) == "previous", "no publication on " + expected);
            }
            Refused(PipeHost.UniqueName(), SettingsStatus.Unreachable);
            await using (var hung = PipeHost.Start(PipeHost.UniqueName(), FakeBehaviour.ReadThenHold))
            {
                Refused(hung.Name, SettingsStatus.Indeterminate);
                Check(hung.RequestFrames == 1, "hung save is never retried");
            }
            await using (var old = PipeHost.Start(PipeHost.UniqueName(), api: 6))
            {
                Refused(old.Name, SettingsStatus.VersionMismatch);
                Check(old.RequestFrames == 0, "old Host never receives a save");
            }
            foreach (var status in new[] { SettingsStatus.Error, SettingsStatus.Busy, SettingsStatus.Timeout })
            {
                await using var peer = PipeHost.Start(PipeHost.UniqueName(), FakeBehaviour.ReplyStatus, replyStatus: status);
                Refused(peer.Name, status);
            }

            Throws<IOException>(() => baseline.Save(file, replace: true, write: stream =>
            {
                stream.WriteByte(1);
                throw new IOException("no space");
            }), "no space during temporary write");
            Check(File.ReadAllText(file) == "previous" && Directory.GetFiles(temp).Length == 1,
                "failed temporary file removed and target intact");
            string snapshot = Path.Combine(temp, "undo", LiveBackup.Snapshot);
            Directory.CreateDirectory(snapshot);
            string Copy(string name) => PersonalFiles.Source(root, name, snapshot);
            void Prepare()
            {
                foreach (string name in PersonalFiles.Learned)
                    File.Copy(PersonalFiles.Target(root, name), Copy(name), true);
            }
            Prepare();
            await using var ok = PipeHost.StartScripted(PipeHost.UniqueName(), (type, payload) =>
                type == MessageType.SettingsSavePersonalDataRequest && payload.Length == 0
                    ? Bytes.Concat(Bytes.U8(0), Bytes.Str(string.Empty)) : null);
            using (File.Open(PersonalFiles.Target(root, PersonalFiles.English),
                FileMode.Open, FileAccess.Read, FileShare.None))
                Check(Run(ok.Name).Status == Outcome.Done && ok.RequestFrames == 1, "use snapshot, never live English");
            using (var input = File.OpenRead(file))
                CheckSame(baseline, PersonalArchive.Read(input, Version));
            Check(!Directory.EnumerateFiles(snapshot).Any(), "delete copies after success");

            Prepare();
            string backups = Path.Combine(temp, "undo");
            var worker = new FakeHost();
            var restore = new BackupOperation(root, backups, Version, worker);
            var live = new LiveBackup(root, backups, Version, new SettingsClient(ok.Name));
            BackupResult AttemptRestore() => BackupOperation.Exclusive(backups,
                () => restore.Restore(baseline, Groups.Both, Catalog));
            var concurrent = live.Export(file, () =>
            {
                // A second Settings instance tries to finish a restore after the
                // first Host reply but before the remaining files are read.
                Check(Task.Run(AttemptRestore).GetAwaiter().GetResult().Status == Outcome.InUse &&
                    worker.Stops == 0, "restore excluded during manual backup");
                return Catalog;
            });
            Check(concurrent.Status == Outcome.Done, "backup completes with a coherent set");
            Check(AttemptRestore().Status == Outcome.Done, "restore can run after backup releases the lease");
            Prepare();
            File.Delete(Copy(PersonalFiles.English));
            Check(Run(ok.Name).Status == Outcome.Done, "failed first English write can leave no English file");
            using (var input = File.OpenRead(file))
                Check(!PersonalArchive.Read(input, Version).Files.ContainsKey(PersonalFiles.English),
                    "no fallback to live English");
            Prepare();
            File.WriteAllText(Copy(PersonalFiles.English), "#schema=2\n");
            Check(Run(ok.Name).Status == Outcome.InvalidFile, "malformed English file remains an error");
            Check(!Directory.EnumerateFiles(snapshot).Any(), "delete copies after validation failure");
            Prepare();
            using (File.Open(Copy(PersonalFiles.English), FileMode.Open, FileAccess.Read, FileShare.None))
                Check(Run(ok.Name).Status == Outcome.FileFailed, "unreadable English snapshot is not silently omitted");
            Prepare();
            File.Delete(Copy(PersonalFiles.History));
            Check(Run(ok.Name).Status == Outcome.FileFailed, "no fallback to live history");
        }
        finally { Directory.Delete(temp, true); }
    }

    internal static void Packaged(string endpoint, string home)
    {
        Section("Packaged live save and learned data");
        var roaming = Path.Combine(home, "AppData", "Roaming");
        if (!endpoint.StartsWith("fusion-r68-backup-", StringComparison.Ordinal) ||
            !Path.IsPathFullyQualified(home) || Environment.GetEnvironmentVariable("USERPROFILE") != home ||
            Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData) != roaming ||
            Path.GetFileName(home) != "backup")
            throw new InvalidOperationException("requires private R68 backup profile");
        string root = Path.Combine(roaming, "Fcitx5");
        string file = Path.Combine(home, "manual.zip");
        var client = new SettingsClient(endpoint);
        string local = Path.Combine(home, "AppData", "Local");
        if (Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData) != local)
            throw new InvalidOperationException("requires private local application data");
        string backups = PersonalFiles.CheckedPath(local, LiveBackup.Backups);
        string snapshot = PersonalFiles.CheckedPath(backups, LiveBackup.Snapshot);
        string Copy(string name) => PersonalFiles.Source(root, name, snapshot);
        SettingsStatus Save() => client.SavePersonalDataAsync(CancellationToken.None).GetAwaiter().GetResult().Status;
        // stage4a exited after a successful request without consuming its snapshot.
        Check(PersonalFiles.Learned.All(name => File.Exists(Copy(name))), "abandoned snapshot");
        using (File.Open(Copy(PersonalFiles.History), FileMode.Open, FileAccess.Read, FileShare.Read))
            Check(Save() == SettingsStatus.Error, "locked leftover must fail");
        // Send the same switch update as the tray, immediately before export.
        var current = client.GetConfigAsync(TraditionalOutput.Uri, CancellationToken.None).GetAwaiter().GetResult();
        var output = TraditionalOutput.Read(current.Value!.Values)!;
        output.Enabled = true;
        var enabled = client.SetConfigAsync(TraditionalOutput.Uri, output.Update(), CancellationToken.None)
            .GetAwaiter().GetResult();
        Check(enabled.IsOk && TraditionalOutput.Read(enabled.Value!.Values) is { Enabled: true },
            "tray conversion switch enabled");
        var export = new LiveBackup(root, backups, Version, client);
        Check(export.Export(file, () => []).Status == Outcome.Done, "back up after learning without restart");
        using var input = File.OpenRead(file);
        var image = PersonalArchive.Read(input, Version);
        const string conversion = "config/fcitx5/conf/chttrans.conf";
        Check(image.Files.TryGetValue(conversion, out var config) &&
            config.SequenceEqual(File.ReadAllBytes(PersonalFiles.Target(root, conversion))) &&
            Encoding.UTF8.GetString(config).Contains("=pinyin", StringComparison.Ordinal),
            "archive includes the just-enabled conversion settings");
        Check(Encoding.UTF8.GetString(image.Files[PersonalFiles.English]).Contains("iphone", StringComparison.OrdinalIgnoreCase),
            "queued English write reached the backup");
        Check(Encoding.UTF8.GetString(image.Files[PersonalFiles.English]).Contains("chatgpt", StringComparison.OrdinalIgnoreCase),
            "English learning succeeded while an earlier snapshot was open");
        Check(!Directory.EnumerateFiles(snapshot).Any(), "consumed snapshot was cleared");
        Check(image.Files[PersonalFiles.History].Length > 29, "learned history in the live backup");
        Directory.Delete(snapshot);
        Directory.Move(Path.Combine(home, "link"), snapshot);
        try
        {
            Check(Save() == SettingsStatus.Error, "Host refuses snapshot junction");
            Check(export.Export(file, () => []).Status == Outcome.FileFailed, "Settings refuses snapshot junction");
            Check(!Directory.EnumerateFileSystemEntries(Path.Combine(home, "sentinel")).Any(), "link target untouched");
        }
        finally { Directory.Delete(snapshot); }
        foreach (var name in new[] { PersonalFiles.Dictionary, PersonalFiles.History })
        {
            using var locked = File.Open(PersonalFiles.Target(root, name), FileMode.Open, FileAccess.Read, FileShare.Read);
            Check(client.SavePersonalDataAsync(CancellationToken.None).GetAwaiter().GetResult().Status == SettingsStatus.Error,
                "failed file replacement is refused even when contents are unchanged");
        }
        Check(client.SavePersonalDataAsync(CancellationToken.None).GetAwaiter().GetResult().IsOk,
            "unchanged files replaced after the locks are gone");
    }
}
