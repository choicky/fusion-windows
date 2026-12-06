using System;
using System.IO;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Net.Http.Headers;
using System.Security.Cryptography;
using System.Text.Json.Nodes;
using System.Threading;
using System.Threading.Tasks;
using Fusion.Settings.Dictionaries;
using Fusion.Settings.Model;

namespace Fusion.Settings.Tests;

internal static class DictionaryCatalogTests
{
    internal static async Task RunAsync()
    {
        Harness.Section("published dictionary catalog and downloads");
        var root = Directory.CreateTempSubdirectory("fusion-catalog-test-");
        try
        {
            DictionaryCatalogConformance.Run(root.FullName);
            var payload = new byte[100000];
            string hash = Convert.ToHexStringLower(SHA256.HashData(payload));
            var index = JsonNode.Parse("""
                {
                  "schema":"fcitx5-moqi-dictionary-index-v4",
                  "min_client_versions":{"windows":"1.2.3","android":"0.1.3.18"},
                  "categories":{
                    "general":{"recommendation_zh":"建议","recommendation_en":"recommendation","short_recommendation_zh":"通用建议"},
                    "proper_noun":{"recommendation_zh":"补充","recommendation_en":"supplement","short_recommendation_zh":"专名建议"}},
                  "build":{"converter":"convert","rule_version":"v1","fcitx5_commit":"TEST_REVISION",
                    "kenlm_commit":"TEST_REVISION","libime_commit":"TEST_REVISION","pinyindict_sha256":"TEST_HASH",
                    "official":{"url":"https://example.com","file":"official","revision":"r",
                      "normalization":"example","sha256":"TEST_HASH","sha256_unpacked":"TEST_HASH"}},
                  "dictionaries":[{
                    "id":"sample","artifact":"sample.dict","display_name":"Sample","size":100000,
                    "display_name_zh":"测试","canonical_name":"Sample Dictionary","category":"general",
                    "entry_count":1,"sha256":"TEST_HASH","source_input_sha256":"TEST_HASH",
                    "license_sha256":"TEST_HASH","license":"License","license_file":"sample.LICENSE",
                    "notice_file":"sample.NOTICE","notice_sha256":"TEST_HASH","license_url":"https://example.com/license",
                    "version":"r","source_repository":"https://example.com","source_revision":"1234567890123456789012345678901234567890",
                    "attribution":"authors","limitations":"sample only","modification_statement":"converted",
                    "attribution_zh":"作者","limitations_zh":"仅供测试","modification_statement_zh":"已转换",
                    "technical_approved":true,"distribution_approved":true,
                    "compatibility":{"format":"LibIME pinyindict","official_dictionary":"official","converter_rule":"v1"}
                  }]
                }
                """.Replace("TEST_HASH", hash, StringComparison.Ordinal)
                   .Replace("TEST_REVISION", new string('a', 40), StringComparison.Ordinal))!;
            string indexPath = Path.Combine(root.FullName, "index.json");
            CatalogResult Load(JsonNode value, Version? productVersion = null)
            {
                File.WriteAllText(indexPath, value.ToJsonString());
                return DictionaryCatalog.Load(indexPath, productVersion ?? new Version(1, 2, 3));
            }
            void CheckInvalid(CatalogResult result, string description, CatalogError expected = CatalogError.Invalid)
            {
                Harness.CheckEqual(expected, result.Error, description);
                Harness.CheckEqual(0, result.Entries.Count, "invalid catalog exposes no entries");
            }
            var valid = Load(index);
            Harness.CheckEqual(CatalogError.None, valid.Error, "valid v4 index");
            Harness.CheckEqual(1, valid.Entries.Count, "approved entry");
            if (valid.Entries.Count != 1)
                return;
            foreach (string field in index["dictionaries"]![0]!.AsObject().Select(pair => pair.Key))
            {
                var missing = index.DeepClone();
                missing["dictionaries"]![0]!.AsObject().Remove(field);
                CheckInvalid(Load(missing), "missing " + field);
            }
            var badSchema = index.DeepClone();
            badSchema["schema"] = "fcitx5-moqi-dictionary-index-v2";
            CheckInvalid(Load(badSchema), "bad schema");
            foreach ((string field, JsonNode value) in new (string, JsonNode)[]
                { ("sha256", JsonValue.Create("123")!), ("license_sha256", JsonValue.Create(new string('g',64))!),
                  ("source_input_sha256", JsonValue.Create("bad")!), ("size", JsonValue.Create(0)!),
                  ("entry_count", JsonValue.Create(-1)!), ("artifact", JsonValue.Create("../sample.dict")!),
                  ("notice_sha256", JsonValue.Create("invalid")!), ("category", JsonValue.Create("other")!),
                  ("source_revision", JsonValue.Create("short")!), ("source_repository", JsonValue.Create("http://example.com")!),
                  ("license_url", JsonValue.Create("http://example.com")!), ("license_file", JsonValue.Create("other.LICENSE")!),
                  ("notice_file", JsonValue.Create("other.NOTICE")!), ("technical_approved", JsonValue.Create("true")!),
                  ("id", JsonValue.Create("../sample")!) })
            {
                var invalid = index.DeepClone();
                invalid["dictionaries"]![0]![field] = value;
                CheckInvalid(Load(invalid), "bad " + field,
                    field is "artifact" or "license_file" or "notice_file" ? CatalogError.InvalidSemantics : CatalogError.Invalid);
            }
            var duplicate = index.DeepClone();
            duplicate["dictionaries"]!.AsArray().Add(duplicate["dictionaries"]![0]!.DeepClone());
            CheckInvalid(Load(duplicate), "duplicate id", CatalogError.InvalidSemantics);
            foreach (string flag in new[] { "technical_approved", "distribution_approved" })
            {
                var excluded = index.DeepClone();
                excluded["dictionaries"]![0]![flag] = false;
                var result = Load(excluded);
                Harness.CheckEqual(CatalogError.None, result.Error, "unapproved catalog is valid");
                Harness.CheckEqual(0, result.Entries.Count, flag + " false hides the entry");
                excluded["dictionaries"]![0]!.AsObject().Remove("notice_sha256");
                CheckInvalid(Load(excluded), "unapproved entries also require notice checksums");
            }
            CheckInvalid(Load(index, new Version(1, 2, 2)), "Windows client below minimum", CatalogError.Incompatible);
            var badMinimum = index.DeepClone();
            badMinimum["min_client_versions"]!["windows"] = "1.x";
            CheckInvalid(Load(badMinimum), "malformed Windows minimum");
            badMinimum["min_client_versions"]!.AsObject().Remove("windows");
            CheckInvalid(Load(badMinimum), "missing Windows minimum");
            var properNoun = index.DeepClone();
            properNoun["dictionaries"]![0]!["category"] = "proper_noun";
            Harness.CheckEqual(DictionaryCategory.ProperNoun, Load(properNoun).Entries.Single().Category,
                "proper noun category is supported");

            var entry = valid.Entries[0];
            Harness.CheckEqual("已转换", entry.ModificationStatementZh, "catalog modification statement exposed to Settings");
            Harness.CheckEqual("作者", entry.AttributionZh, "catalog attribution exposed to Settings");
            Harness.CheckEqual("仅供测试", entry.LimitationsZh, "catalog limitations exposed to Settings");
            Harness.CheckEqual("通用建议", valid.GeneralRecommendationZh, "catalog general short recommendation");
            Harness.CheckEqual("专名建议", valid.ProperNounRecommendationZh, "catalog proper noun short recommendation");
            using var handler = new FakeHttp(payload);
            using var http = new HttpClient(handler);
            var downloader = new DictionaryDownloader(http, "choicky/fusion-dictionaries", "dictionary-v1.2.0", root.FullName);
            using (var result = await downloader.DownloadAsync(entry, null, default))
            {
                Harness.CheckEqual(DownloadError.None, result.Error, "download success");
                Harness.CheckEqual("sample.dict", Path.GetFileName(result.Path), "Host import basename");
                Harness.Check(result.Path != null && File.ReadAllBytes(result.Path).AsSpan().SequenceEqual(payload),
                    "verified bytes unchanged");
            }
            Harness.CheckEqual(0, root.GetDirectories().Length, "success cleanup after import");
            var terms = await downloader.FetchTermsAsync(entry, default);
            Harness.CheckEqual(DownloadError.None, terms.Error, "license and notice verified");
            async Task Failure(DownloadError expected,
                IProgress<long>? progress = null, CancellationToken token = default, DictionaryCatalogEntry? offered = null)
            {
                using var result = await downloader.DownloadAsync(offered ?? entry, progress, token);
                Harness.CheckEqual(expected, result.Error, "download failure " + expected);
                Harness.Check(result.Path == null, "no unverified file returned");
                Harness.CheckEqual(0, root.GetDirectories().Length, "temporary files removed");
            }
            handler.Payload = new byte[99];
            await Failure(DownloadError.SizeMismatch);
            handler.Payload = (byte[])payload.Clone();
            handler.Payload[0] = 1;
            await Failure(DownloadError.HashMismatch);
            handler.Payload = payload;
            using var stop = new CancellationTokenSource();
            var cancel = new CancelProgress(stop);
            await Failure(DownloadError.Cancelled, cancel, stop.Token);
            Harness.Check(cancel.Bytes > 0 && cancel.Bytes < entry.Size, "cancelled mid-stream");
            var large = index.DeepClone();
            large["dictionaries"]![0]!["size"] = long.MaxValue;
            await CheckResumeAsync(entry, handler, http, downloader, root.FullName);
            var oversized = Load(large).Entries.Single();
            int before = handler.Requests;
            await Failure(DownloadError.NotEnoughSpace, offered: oversized);
            Harness.CheckEqual(before, handler.Requests, "disk check precedes HTTP");
            handler.Fail = true;
            await Failure(DownloadError.Network);
            handler.Fail = false;
            var changed = index.DeepClone();
            changed["dictionaries"]![0]!["sha256"] = new string('a', 64);
            await CheckPendingInstallAsync(entry, Load(changed).Entries.Single(), handler, http,
                downloader, root.FullName, payload);
        }
        finally
        {
            root.Delete(recursive: true);
        }
    }

    private static async Task CheckResumeAsync(DictionaryCatalogEntry entry, FakeHttp handler,
        HttpClient http, DictionaryDownloader original, string cache)
    {
        const string repository = "choicky/fusion-dictionaries";
        const string tag = "dictionary-v1.2.0";
        var restarted = new DictionaryDownloader(http, repository, tag, cache);
        async Task<long> PauseAsync()
        {
            using var pause = new CancellationTokenSource();
            var progress = new CancelProgress(pause);
            using var result = await original.DownloadAsync(entry, progress, default, pause.Token);
            Harness.CheckEqual(DownloadError.Paused, result.Error, "pause returns typed status");
            Harness.Check(result.Path == null, "pause exposes no unverified file");
            long saved = restarted.GetPausedBytes(entry);
            Harness.Check(saved > 0 && saved < entry.Size, "another downloader finds the partial in the cache");
            return saved;
        }

        long offset = await PauseAsync();
        using (var result = await restarted.DownloadAsync(entry, null, default))
        {
            Harness.CheckEqual(DownloadError.None, result.Error, "resumed bytes verified");
            Harness.CheckEqual<long?>(offset, handler.LastRange, "resume starts at the saved offset");
        }

        offset = await PauseAsync();
        handler.IgnoreRange = true;
        using (var result = await restarted.DownloadAsync(entry, null, default))
        {
            Harness.CheckEqual(DownloadError.None, result.Error, "full response replaces the partial");
            Harness.CheckEqual<long?>(offset, handler.LastRange, "server ignored a real Range request");
        }
        handler.IgnoreRange = false;

        await PauseAsync();
        handler.WrongRange = true;
        int requests = handler.Requests;
        using (var result = await restarted.DownloadAsync(entry, null, default))
        {
            Harness.CheckEqual(DownloadError.None, result.Error, "invalid Content-Range restarts");
            Harness.CheckEqual(requests + 2, handler.Requests, "retry requested the full file");
            Harness.Check(handler.LastRange == null, "retry omitted Range");
        }
        handler.WrongRange = false;

        await PauseAsync();
        File.WriteAllText(Path.Combine(cache, entry.Id + ".json"), """{"ReleaseTag":"changed"}""");
        Harness.CheckEqual(0L, restarted.GetPausedBytes(entry), "sidecar mismatch hides the partial");
        using (var result = await restarted.DownloadAsync(entry, null, default))
        {
            Harness.CheckEqual(DownloadError.None, result.Error, "sidecar mismatch restarts");
            Harness.Check(handler.LastRange == null, "mismatching sidecar did not send Range");
        }

        await PauseAsync();
        var upgraded = new DictionaryDownloader(http, repository, "dictionary-v2.0.0", cache);
        Harness.CheckEqual(0L, upgraded.GetPausedBytes(entry), "v2.0 catalog does not offer a v1.2 paused download");
        requests = handler.Requests;
        using (var result = await upgraded.DownloadAsync(entry, null, default))
        {
            Harness.CheckEqual(DownloadError.None, result.Error, "v2.0 download replaces the old partial");
            Harness.CheckEqual(requests + 1, handler.Requests, "v2.0 sends one full request");
            Harness.Check(handler.LastRange is null, "v2.0 does not send the old release's Range");
        }

        await PauseAsync();
        Harness.CheckEqual(DownloadError.None, restarted.CancelCached(entry), "cancel saved partial");
        Harness.Check(!File.Exists(Path.Combine(cache, entry.Id + ".part"))
            && !File.Exists(Path.Combine(cache, entry.Id + ".json")), "cancel removes partial and sidecar");
    }

    private static async Task CheckPendingInstallAsync(DictionaryCatalogEntry entry, DictionaryCatalogEntry changed,
        FakeHttp handler, HttpClient http, DictionaryDownloader downloader, string cache, byte[] payload)
    {
        const string repository = "choicky/fusion-dictionaries";
        var part = Path.Combine(cache, entry.Id + ".part");
        var sidecar = Path.Combine(cache, entry.Id + ".json");
        var restarted = new DictionaryDownloader(http, repository, "dictionary-v2.0.0", cache);

        async Task KeepAsync(bool overwrite)
        {
            using var result = await downloader.DownloadAsync(entry, null, default);
            Harness.CheckEqual(DownloadError.None, result.Error, "fixture: download or retry succeeded");
            result.CompleteImport(SettingsStatus.Busy, overwrite);
        }

        bool IsCleared() => !File.Exists(part) && !File.Exists(sidecar);

        Harness.Section("catalog import keeps verified file only on Busy");
        foreach (var status in Enum.GetValues<SettingsStatus>().Where(status => status != SettingsStatus.Busy))
        {
            using (var result = await downloader.DownloadAsync(entry, null, default))
            {
                Harness.CheckEqual(DownloadError.None, result.Error, "fixture: verified download for " + status);
                result.CompleteImport(status, overwrite: false);
            }
            Harness.Check(IsCleared(), "non-Busy reply does not retain bytes: " + status);
        }
        await KeepAsync(overwrite: true);
        Harness.Check(File.ReadAllBytes(part).AsSpan().SequenceEqual(payload), "Busy keeps the verified bytes");
        Harness.CheckEqual(0L, restarted.GetPausedBytes(entry), "verified bytes are not a paused download");
        Harness.CheckEqual(0, Directory.GetDirectories(cache).Length, "Busy releases the staging directory");

        Harness.Section("catalog pending install survives Settings restart");
        Harness.Check(restarted.HasPendingInstall(entry), "reopened cache finds the same artifact across release tags");
        var state = DictionaryRowState.Resolve(entry, null, null, DictionaryTransfer.PendingInstall, connected: true);
        Harness.CheckEqual(DictionaryState.PendingInstall, state.State, "pending row status");
        Harness.CheckEqual(DictionaryActions.RetryInstall | DictionaryActions.Cancel, state.Actions, "pending row actions");
        state = DictionaryRowState.Resolve(entry, null, null, DictionaryTransfer.PendingInstall, connected: false);
        Harness.CheckEqual(DictionaryActions.Cancel, state.Actions, "disconnected row can cancel");

        Harness.Section("catalog retry re-verifies size and SHA-256 before import");
        int requests = handler.Requests;
        using (var result = await restarted.DownloadAsync(entry, null, default))
        {
            Harness.CheckEqual(DownloadError.None, result.Error, "retry uses verified cached bytes");
            Harness.CheckEqual<bool?>(true, result.PendingOverwrite, "retry preserves update intent");
            Harness.CheckEqual(requests, handler.Requests, "verified retry sends no HTTP requests");
            result.CompleteImport(SettingsStatus.Busy, overwrite: true);
        }
        Harness.Check(restarted.HasPendingInstall(entry), "a second Busy keeps the retry available");
        var corrupt = (byte[])payload.Clone();
        corrupt[0] ^= 1;
        foreach (var invalid in new[] { corrupt, payload[..^1] })
        {
            File.WriteAllBytes(part, invalid);
            requests = handler.Requests;
            using var result = await restarted.DownloadAsync(entry, null, default);
            Harness.CheckEqual(DownloadError.None, result.Error, "invalid retained file falls back to download");
            Harness.CheckEqual(requests + 1, handler.Requests, "fallback sends one HTTP request");
            Harness.Check(handler.LastRange is null, "fallback downloads the entire artifact");
            Harness.Check(result.Path is not null && File.ReadAllBytes(result.Path).AsSpan().SequenceEqual(payload),
                "fallback stages the original verified bytes");
            result.CompleteImport(SettingsStatus.Busy, overwrite: true);
        }

        Harness.Section("catalog successful retry deletes the retained file");
        using (var result = await restarted.DownloadAsync(entry, null, default))
        {
            Harness.CheckEqual(DownloadError.None, result.Error, "fixture: verified retry");
            result.CompleteImport(SettingsStatus.Ok, overwrite: true);
        }
        Harness.Check(IsCleared() && !restarted.HasPendingInstall(entry), "success clears the retained file and state");

        Harness.Section("catalog artifact hash change deletes the retained file");
        await KeepAsync(overwrite: false);
        Harness.Check(!restarted.HasPendingInstall(changed), "changed hash hides retry");
        Harness.Check(IsCleared(), "changed hash deletes artifact and identity");

        Harness.Section("catalog cancel deletes the retained file");
        await KeepAsync(overwrite: false);
        Harness.Check(restarted.HasPendingInstall(entry), "fixture: canceled file was retained");
        Harness.CheckEqual(DownloadError.None, restarted.CancelCached(entry), "cancel succeeds");
        Harness.Check(IsCleared() && !restarted.HasPendingInstall(entry), "cancel removes bytes and retry state");
    }

    private sealed class CancelProgress(CancellationTokenSource source) : IProgress<long>
    {
        public long Bytes { get; private set; }
        public void Report(long value)
        {
            Bytes = value;
            if (value > 0)
                source.Cancel();
        }
    }

    private sealed class FakeHttp(byte[] initial) : HttpMessageHandler
    {
        public byte[] Payload { get; set; } = initial;
        public bool Fail { get; set; }
        public int Requests { get; private set; }
        public bool IgnoreRange { get; set; }
        public bool WrongRange { get; set; }
        public long? LastRange { get; private set; }

        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            ++Requests;
            if (Fail)
                throw new HttpRequestException("offline");
            LastRange = request.Headers.Range?.Ranges.Single().From;
            if (LastRange is long offset && !IgnoreRange)
            {
                var content = new ByteArrayContent(Payload[(int)offset..]);
                content.Headers.ContentRange = new ContentRangeHeaderValue(
                    WrongRange ? offset - 1 : offset, Payload.Length - 1, Payload.Length);
                return Task.FromResult(new HttpResponseMessage(HttpStatusCode.PartialContent) { Content = content });
            }
            return Task.FromResult(new HttpResponseMessage(HttpStatusCode.OK) { Content = new ByteArrayContent(Payload) });
        }
    }
}
