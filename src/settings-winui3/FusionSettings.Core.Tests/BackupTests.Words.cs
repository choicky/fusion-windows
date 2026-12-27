using System;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Fusion.Settings.Backup;
using Fusion.Settings.Client;
using Fusion.Settings.Model;
using PipeHost = Fusion.Settings.Tests.FakeHost;
using static Fusion.Settings.Tests.Harness;

namespace Fusion.Settings.Tests;

internal static partial class BackupTests
{
    internal static async Task WordClientAsync()
    {
        Section("Learned word mutation uncertainty");
        await using var stopped = PipeHost.Start(PipeHost.UniqueName(), FakeBehaviour.ReadThenClose);
        var client = new SettingsClient(stopped.Name);
        var lost = await client.EditWordAsync(WordAction.Add, new("lü", "绿"));
        Check(lost.IsUncertain && stopped.RequestFrames == 1, "lost edit response never replays");
        await using var old = PipeHost.Start(PipeHost.UniqueName(), api: 6);
        var refused = await new SettingsClient(old.Name).EditWordAsync(WordAction.Remove, new("lü", "绿"));
        Check(refused.Status == SettingsStatus.VersionMismatch && old.RequestFrames == 0, "API 6 sees no edit");
    }

    // Each phase gets a fresh packaged Host, except the offline restore between two runs.
    internal static async Task WordsAsync(string endpoint, string home, string phase)
    {
        string roaming = Path.Combine(home, "AppData", "Roaming");
        string local = Path.Combine(home, "AppData", "Local");
        if (!endpoint.StartsWith("fusion-r68-r87-", StringComparison.Ordinal) ||
            !Path.IsPathFullyQualified(home) || Path.GetFileName(home) != "r87" ||
            Environment.GetEnvironmentVariable("USERPROFILE") != home ||
            Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData) != roaming ||
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData) != local)
            throw new InvalidOperationException("requires private R87 profile");
        string root = Path.Combine(roaming, "Fcitx5");
        string zip = Path.Combine(home, "words.zip");
        string backups = PersonalFiles.CheckedPath(local, LiveBackup.Backups);
        var client = new SettingsClient(endpoint);
        var second = new SettingsClient(endpoint);
        var entry = new LearnedWord("lü", "绿");
        var changed = new LearnedWord("lu", entry.Word);
        async Task<bool> Has(string pinyin) =>
            (await client.SearchWordsAsync(entry.Word, 0, 10)).Value!.Rows.Any(r => r.Reading == pinyin);
        switch (phase)
        {
            case "add":
                Check((await client.SearchWordsAsync("", 0, 1)).Value is { Total: 0, Rows.Count: 0 },
                    "empty page");
                Check((await client.EditWordAsync(WordAction.Add, new("!", entry.Word))).Error == "reading",
                    "engine checks reading");
                Check((await client.EditWordAsync(WordAction.Add, new("lü", ""))).Error == "word",
                    "engine checks text");
                Check((await client.EditWordAsync(WordAction.Add, entry)).IsOk, "add umlaut");
                Check((await second.EditWordAsync(WordAction.Add, entry)).Status == SettingsStatus.Exists,
                    "second client duplicate");
                var first = (await client.SearchWordsAsync("", 0, 1)).Value!;
                Check(first.Total == 1 && first.Rows.Count == 1, "first page");
                Check((await second.EditWordAsync(WordAction.Add, new("ni", "你"))).IsOk, "other client adds");
                Check((await client.SearchWordsAsync("", 1, 1, first.Revision)).Status == SettingsStatus.Conflict,
                    "refuse mixed pages");
                first = (await client.SearchWordsAsync("", 0, 1)).Value!;
                var next = (await client.SearchWordsAsync("", 1, 1, first.Revision)).Value!;
                Check(next.Total == 2 && next.Rows.Single() != first.Rows.Single(), "consistent second page");
                break;
            case "change":
                Check(await Has("lv") && (await second.SearchWordsAsync("lü", 0, 1)).Value!.Total == 1,
                    "restart after add, search by characters and pinyin");
                foreach (var name in new[] { PersonalFiles.Dictionary, PersonalFiles.History })
                {
                    string file = PersonalFiles.Target(root, name);
                    string dict = PersonalFiles.Target(root, PersonalFiles.Dictionary);
                    var before = File.ReadAllBytes(dict);
                    using var locked = File.Open(file, FileMode.Open, FileAccess.Read, FileShare.Read);
                    var failure = await client.EditWordAsync(WordAction.Change, entry, changed.Reading);
                    Check(failure.Status == SettingsStatus.Error &&
                        failure.Error == (name == PersonalFiles.Dictionary ? "dictionary" : "history"),
                        "save failure mapped");
                    Check(before.SequenceEqual(File.ReadAllBytes(dict)) && await Has("lv") && !await Has("lu"),
                        "previous dictionary on disk and live after failure");
                }
                Check((await client.EditWordAsync(WordAction.Change, entry, changed.Reading)).IsOk, "change");
                Check((await second.EditWordAsync(WordAction.Remove, entry)).Status == SettingsStatus.Conflict,
                    "stale removal refused");
                break;
            case "remove":
                Check(await Has("lu") && !await Has("lv"), "restart after change");
                var text = Path.Combine(home, "words.txt");
                Check((await client.ExportWordsAsync(text)).Value == 2 &&
                    File.ReadAllLines(text).Contains("绿\tlu"), "UTF-8 export");
                Check(new LiveBackup(root, backups, Version, client).Export(zip, () => []).Status == Outcome.Done,
                    "backup after change");
                Check((await client.EditWordAsync(WordAction.Remove, changed)).IsOk, "remove");
                break;
            case "absent":
                Check(!await Has("lu"), "restart after removal");
                break;
            case "restore":
                using (var stream = File.OpenRead(zip))
                    Check(new BackupOperation(root, backups, Version, new FakeHost()).Restore(
                        PersonalArchive.Read(stream, Version), Groups.Words, []).Status == Outcome.Done,
                        "offline restore of words");
                break;
            case "restored":
                Check(await Has("lu"), "restored word is visible");
                break;
            default: throw new InvalidOperationException();
        }
    }
}
