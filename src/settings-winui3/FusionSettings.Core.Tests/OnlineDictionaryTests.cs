using System;
using System.IO;
using System.Linq;
using System.Net.Http;
using System.Security.Cryptography;
using System.Threading.Tasks;
using Fusion.Settings.Client;
using Fusion.Settings.Dictionaries;
using Fusion.Settings.Model;

namespace Fusion.Settings.Tests;

internal static class OnlineDictionaryTests
{
    internal static async Task RunAsync(string endpoint, string catalogDir, string repository, string tag, Version version, string tempRoot)
    {
        Harness.Section("isolated Host with the released dictionary");
        var catalog = DictionaryCatalog.Load(Path.Combine(catalogDir, "index.json"), version);
        Harness.CheckEqual(CatalogError.None, catalog.Error, catalog.Detail ?? "release catalog");
        var entry = catalog.Entries.SingleOrDefault(item => item.Id == "rime-wanxiang");
        if (entry == null)
        {
            Harness.Check(false, "rime-wanxiang is offered");
            return;
        }

        var host = new SettingsClient(endpoint, TimeSpan.FromSeconds(60));
        var initial = await host.ListDictionariesAsync(default);
        Harness.CheckEqual(SettingsStatus.Ok, initial.Status, initial.Error);
        if (initial.Value == null || initial.Value.Entries.Any(item => item.IsUser && item.Name == entry.Id))
        {
            Harness.Check(false, "isolated profile starts without the test dictionary");
            return;
        }

        using var http = new HttpClient();
        var downloader = new DictionaryDownloader(http, repository, tag, tempRoot);
        var terms = await downloader.FetchTermsAsync(entry, default);
        Harness.CheckEqual(DownloadError.None, terms.Error, "released license and notice verified");
        if (terms.Error != DownloadError.None)
            return;
        using var download = await downloader.DownloadAsync(entry, null, default);
        Harness.CheckEqual(DownloadError.None, download.Error, "released artifact verified");
        if (download.Path is not { } file)
            return;
        using (var stream = File.OpenRead(file))
            Console.WriteLine($"Verified {Path.GetFileName(file)} bytes={stream.Length} sha256={Convert.ToHexString(SHA256.HashData(stream))}");

        var imported = await host.ImportDictionaryAsync(file, overwrite: false, enabledAfterImport: false, default);
        Harness.CheckEqual(SettingsStatus.Ok, imported.Status, imported.Error);
        if (imported.Value == null)
            return;
        var importedItem = imported.Value.List.Entries.SingleOrDefault(item => item.IsUser && item.Name == entry.Id);
        Harness.Check(importedItem is { Enabled: false } && importedItem.Size == entry.Size,
            "import reply lists the disabled dictionary with its exact size");
        Console.WriteLine($"Imported name={importedItem?.Name} enabled={importedItem?.Enabled} bytes={importedItem?.Size}");

        var enabled = await host.SetDictionaryEnabledAsync(entry.Id, true, default);
        Harness.CheckEqual(SettingsStatus.Ok, enabled.Status, enabled.Error);
        Harness.Check(enabled.Value?.Entries.Any(item => item.IsUser && item.Name == entry.Id && item.Enabled) == true,
            "the downloaded dictionary enables successfully");
        var disabled = await host.SetDictionaryEnabledAsync(entry.Id, false, default);
        Harness.CheckEqual(SettingsStatus.Ok, disabled.Status, disabled.Error);
        var disabledItem = disabled.Value?.Entries.SingleOrDefault(item => item.IsUser && item.Name == entry.Id);
        Harness.Check(disabledItem is { Enabled: false }, "disabled dictionary stays listed");
        Console.WriteLine($"Disabled name={disabledItem?.Name} enabled={disabledItem?.Enabled}");

        // Disabling cancels the addon's pending dictionary load. A load already reading
        // the file can finish after the disable reply and briefly prevent deletion.
        var deleted = await host.DeleteDictionaryAsync(entry.Id, default);
        for (int attempt = 0; attempt < 50 && deleted.Status == SettingsStatus.Error
            && deleted.Error.StartsWith("The dictionary file could not be deleted:", StringComparison.Ordinal); ++attempt)
        {
            if (attempt == 0)
                Console.WriteLine($"Delete initially refused: {deleted.Error}");
            await Task.Delay(100);
            deleted = await host.DeleteDictionaryAsync(entry.Id, default);
        }
        Harness.CheckEqual(SettingsStatus.Ok, deleted.Status, deleted.Error);
        bool absent = deleted.Value != null && deleted.Value.Entries.All(item => !item.IsUser || item.Name != entry.Id);
        Harness.Check(absent, "deleted dictionary absent");
        Console.WriteLine($"Deleted name={entry.Id} absent={absent}");
    }
}
