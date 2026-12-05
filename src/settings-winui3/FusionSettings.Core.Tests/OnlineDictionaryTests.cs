using System;
using System.IO;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Threading;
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

        using var handler = new RangeTrace();
        using var http = new HttpClient(handler);
        var downloader = new DictionaryDownloader(http, repository, tag, tempRoot);
        var terms = await downloader.FetchTermsAsync(entry, default);
        Harness.CheckEqual(DownloadError.None, terms.Error, "released license and notice verified");
        if (terms.Error != DownloadError.None)
            return;
        using var pause = new CancellationTokenSource();
        var checkpoint = new PauseMidstream(entry.Size, pause);
        using (var paused = await downloader.DownloadAsync(entry, checkpoint, default, pause.Token))
            Harness.CheckEqual(DownloadError.Paused, paused.Error, "paused before the complete download");
        var reopened = new DictionaryDownloader(http, repository, tag, tempRoot);
        var offset = reopened.GetPausedBytes(entry);
        Harness.Check(offset > 0 && offset < entry.Size, "a new downloader sees the paused bytes");
        Console.WriteLine($"Paused {entry.Id} at {offset}/{entry.Size} bytes");
        using var download = await reopened.DownloadAsync(entry, null, default);
        Harness.CheckEqual<long?>(offset, handler.RequestedOffset, "resume used the saved HTTP Range offset");
        Harness.CheckEqual(HttpStatusCode.PartialContent, handler.Status, "release server honored Range");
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

        var deleted = await host.DeleteDictionaryAsync(entry.Id, default);
        Console.WriteLine($"Delete attempt 1: {deleted.Status} {deleted.Error}");
        Harness.CheckEqual(SettingsStatus.Ok, deleted.Status, deleted.Error);
        bool absent = deleted.Value != null && deleted.Value.Entries.All(item => !item.IsUser || item.Name != entry.Id);
        Harness.Check(absent, "deleted dictionary absent");
        Console.WriteLine($"Deleted name={entry.Id} absent={absent}");
    }

    private sealed class PauseMidstream(long size, CancellationTokenSource pause) : IProgress<long>
    {
        public void Report(long value)
        {
            if (value >= size / 4 && value < size)
                pause.Cancel();
        }
    }

    private sealed class RangeTrace() : DelegatingHandler(new HttpClientHandler())
    {
        public long? RequestedOffset { get; private set; }
        public HttpStatusCode Status { get; private set; }

        protected override async Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            var response = await base.SendAsync(request, token).ConfigureAwait(false);
            if (request.Headers.Range?.Ranges.Single().From is long offset)
            {
                RequestedOffset = offset;
                Status = response.StatusCode;
                Console.WriteLine($"Resume Range=bytes={offset}- HTTP={(int)Status} Content-Range={response.Content.Headers.ContentRange}");
            }
            return response;
        }
    }
}
