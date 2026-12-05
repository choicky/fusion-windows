using System;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Fusion.Settings.Client;
using Fusion.Settings.Model;
using Fusion.Settings.Workspace;

namespace Fusion.Settings.Tests;

internal static class DictionaryReplacementTests
{
    public static async Task RunAsync(string endpoint, string profile, CancellationToken cancellation)
    {
        var client = new SettingsClient(endpoint, TimeSpan.FromSeconds(30));
        await OverwriteAndDeleteDuringLoadAsync(client, profile, cancellation).ConfigureAwait(false);
        await BusyPreservesDictionaryAsync(client, profile, cancellation).ConfigureAwait(false);
    }

    private static async Task OverwriteAndDeleteDuringLoadAsync(SettingsClient client, string profile,
        CancellationToken cancellation)
    {
        const string name = "settings-load-race";
        Harness.Section("dictionary replacement: immediate overwrite during background read");
        var large = Path.Combine(profile, name + ".txt");
        var other = Directory.CreateDirectory(Path.Combine(profile, "replacement")).FullName;
        var replacement = Path.Combine(other, name + ".txt");
        WriteLargeDictionary(large);
        await File.WriteAllTextAsync(replacement, "墨珂 mo'ke 1000\n", cancellation).ConfigureAwait(false);

        var original = await client.ImportDictionaryAsync(large, false, true, cancellation).ConfigureAwait(false);
        var overwritten = await client.ImportDictionaryAsync(replacement, true, false, cancellation)
            .ConfigureAwait(false);
        Harness.Check(original.Value is { Entry.Enabled: true } old && old.Entry.Size > 5_000_000,
            $"the initial enabled dictionary has a large trie ({original.Status} {original.Error})");
        Harness.Check(overwritten.IsOk, $"the immediate overwrite succeeds ({overwritten.Status} {overwritten.Error})");
        Harness.Check(overwritten.Value is { Entry.Enabled: true } updated &&
            original.Value is { } previous && updated.Entry.Size < previous.Entry.Size,
            "the replacement is installed and the catalog update keeps the dictionary enabled");

        Harness.Section("dictionary replacement: immediate delete during background read");
        var reloaded = await client.ImportDictionaryAsync(large, true, true, cancellation).ConfigureAwait(false);
        var deleted = await client.DeleteDictionaryAsync(name, cancellation).ConfigureAwait(false);
        Harness.Check(reloaded.Value is { Entry.Enabled: true } loaded && loaded.Entry.Size > 5_000_000,
            $"the large enabled trie is queued for loading again ({reloaded.Status} {reloaded.Error})");
        Harness.Check(deleted.Value is { } list && list.Entries.All(entry => entry.Name != name),
            $"the immediate delete succeeds and removes the dictionary ({deleted.Status} {deleted.Error})");
    }

    private static async Task BusyPreservesDictionaryAsync(SettingsClient client, string profile,
        CancellationToken cancellation)
    {
        const string name = "settings-delete-busy";
        Harness.Section("dictionary replacement: Busy delete and catalog update preserve the installed state");
        var file = Path.Combine(profile, name + ".txt");
        await File.WriteAllTextAsync(file, "墨珂 mo'ke 1000\n", cancellation).ConfigureAwait(false);
        var initial = await client.ImportDictionaryAsync(file, false, true, cancellation).ConfigureAwait(false);
        Harness.Check(initial.Value is { Entry.Enabled: true },
            $"the test dictionary is enabled before a delete is blocked ({initial.Status} {initial.Error})");
        var installedPath = Directory.EnumerateFiles(profile, name + ".dict", SearchOption.AllDirectories)
            .SingleOrDefault();
        Harness.Check(installedPath is not null, "the installed dictionary is inside the isolated profile");
        if (initial.Value is not { } original || installedPath is null)
            return;

        var marker = installedPath + ".disable";
        SettingsResult<DictionaryList> deleted;
        // A reader without delete sharing models a load that outlasts the retry budget.
        using (new FileStream(installedPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
        {
            var deletion = client.DeleteDictionaryAsync(name, cancellation);
            // The temporary marker proves the delete is in its on-loop callback. The catalog's
            // follow-up uses a separate pipe request with the same flags as CatalogDictionaryRow.
            while (!File.Exists(marker) && !deletion.IsCompleted)
                await Task.Delay(1, cancellation).ConfigureAwait(false);
            var markerSeen = File.Exists(marker);
            var update = await client.ImportDictionaryAsync(file, true, false, cancellation).ConfigureAwait(false);
            deleted = await deletion.ConfigureAwait(false);
            Harness.Check(markerSeen, "the catalog update was submitted during the blocked delete");
            Harness.CheckEqual(SettingsStatus.Busy, update.Status, "the catalog overwrite receives Busy");
            var busy = SettingsWorkspace.Describe(SettingsStatus.Busy, string.Empty);
            Harness.CheckEqual(busy, SettingsWorkspace.Describe(update.Status, update.Error),
                "the catalog import uses the shared Busy text");
            Harness.CheckEqual(busy, SettingsWorkspace.Describe(deleted.Status, deleted.Error),
                "the delete uses the shared Busy text");

            var denied = await client.ImportDictionaryAsync(file, true, false, cancellation).ConfigureAwait(false);
            Harness.CheckEqual(SettingsStatus.Error, denied.Status, "a persistent replacement denial is Error");
            const string prefix = "The dictionary file could not be replaced: ";
            Harness.Check(denied.Error.StartsWith(prefix, StringComparison.Ordinal) &&
                denied.Error.Length > prefix.Length, "the replacement error includes the Win32 error text");
        }

        Harness.CheckEqual(SettingsStatus.Busy, deleted.Status, "the blocked delete returns Busy after the wait");
        Harness.Check(deleted.Error.Contains("still being loaded", StringComparison.Ordinal),
            "the Host explains the sharing violation and offers a retry");
        var listed = await client.ListDictionariesAsync(cancellation).ConfigureAwait(false);
        Harness.CheckEqual(original.Entry, listed.Value?.Entries.SingleOrDefault(entry => entry.Name == name),
            "the same installed dictionary and enabled state survive both Busy replies");
        Harness.Check(!File.Exists(marker), "the temporary disable marker was rolled back");
        await client.DeleteDictionaryAsync(name, cancellation).ConfigureAwait(false);
    }

    private static void WriteLargeDictionary(string path)
    {
        const string glyphs = "阿八擦搭蛾发噶哈击咖";
        string[] syllables = ["a", "ba", "ca", "da", "e", "fa", "ga", "ha", "ji", "ka"];
        using var output = new StreamWriter(path, false, new UTF8Encoding(false));
        var word = new char[6];
        var pronunciation = new string[6];
        for (int i = 0; i < 600_000; i++)
        {
            int number = i;
            for (int digit = word.Length - 1; digit >= 0; digit--)
            {
                int index = number % 10;
                word[digit] = glyphs[index];
                pronunciation[digit] = syllables[index];
                number /= 10;
            }
            output.Write(word);
            output.Write(' ');
            output.Write(string.Join("'", pronunciation));
            output.WriteLine(" 1000");
        }
    }
}
