using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Pipes;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Fusion.Settings.Client;
using Fusion.Settings.Ipc;
using Fusion.Settings.Model;
using Fusion.Settings.Presentation;
using Fusion.Settings.Workspace;

namespace Fusion.Settings.Tests;

internal static class CustomPhraseTests
{
    internal static void CheckCodec()
    {
        Harness.Section("custom phrase request and reply bounds");
        var revision = new string('a', WireLimits.CustomPhraseRevisionLength);
        var row = new CustomPhraseRow("r", int.MaxValue, "\u4e00\n\"quoted\"\\path", false);
        var request = CustomPhraseCodec.EncodeSave(revision, new[] { row, row });
        var reader = new ProtoReader(request);
        Harness.Check(reader.TryString(out var actualRevision) && actualRevision == revision, "request preserves revision");
        Harness.Check(reader.TryU32(out var count) && count == 2, "request keeps duplicate row count");
        Harness.Check(reader.TryString(out var key) && key == row.Key &&
            reader.TryString(out var text) && text == row.Value, "request preserves UTF-8, quotes, escapes and newline");
        Harness.Check(reader.TryU32(out var order) && order == int.MaxValue &&
            reader.TryU8(out var enabled) && enabled == 0, "request keeps maximum order and disabled flag");

        Harness.Throws<ArgumentException>(() => CustomPhraseCodec.EncodeSave("short", []), "short revision rejected");
        Harness.Throws<ArgumentException>(() => CustomPhraseCodec.EncodeSave(revision, [row with { Order = 0 }]),
            "zero order rejected by the client");
        Harness.Throws<ArgumentException>(() => CustomPhraseCodec.EncodeSave(revision, [row with { Value = "\ud800" }]),
            "unpaired UTF-16 surrogate rejected before transport");
        Harness.Throws<ArgumentException>(() => CustomPhraseCodec.EncodeSave(revision,
            Enumerable.Repeat(row, WireLimits.MaxCustomPhraseRows + 1).ToArray()), "row count bound enforced");
        Harness.Throws<ArgumentException>(() => CustomPhraseCodec.EncodeSave(revision,
            Enumerable.Repeat(row with { Value = new string('x', WireLimits.MaxStringLength) }, 8).ToArray()),
            "aggregate payload bound enforced");

        var reply = new ProtoWriter();
        reply.Text(revision);
        reply.U8(1); // noncanonical
        reply.U32(1);
        reply.Text(row.Key);
        reply.Text(row.Value);
        reply.U32((uint)row.Order);
        reply.U8(0);
        Harness.Check(CustomPhraseCodec.TryDecodeSnapshot(new ProtoReader(reply.ToArray()), out var snapshot) &&
            snapshot.Noncanonical && snapshot.Revision == revision && snapshot.Rows.SequenceEqual(new[] { row }),
            "reply preserves the fields, revision and noncanonical warning");
        var malformed = reply.ToArray();
        malformed[^1] = 2;
        Harness.Check(!CustomPhraseCodec.TryDecodeSnapshot(new ProtoReader(malformed), out _), "invalid enable flag");
        Harness.Check(!CustomPhraseCodec.TryDecodeSnapshot(new ProtoReader(reply.ToArray()[..^1]), out _), "truncated reply");
        reply.U8(0);
        Harness.Check(!CustomPhraseCodec.TryDecodeSnapshot(new ProtoReader(reply.ToArray()), out _), "trailing payload");
    }

    internal static async Task RunAsync(string endpoint, string profile, CancellationToken token)
    {
        var client = new SettingsClient(endpoint, TimeSpan.FromSeconds(10));
        string path = UserPhrasePath(profile);
        string? fallback = Environment.GetEnvironmentVariable("FUSION_SETTINGS_PHRASE_FALLBACK");
        string? fallbackHash = fallback is null ? null : Hash(fallback);

        Harness.Section("custom phrase v4 Host, fallback, and canonical round trip");
        var initial = await client.ReadCustomPhrasesAsync(token).ConfigureAwait(false);
        Harness.CheckEqual(SettingsStatus.Ok, initial.Status, initial.Error);
        Harness.Check(!File.Exists(path), "the isolated profile has no user custom phrase file");
        if (initial.Value is not { } baseline)
            return;
        if (fallback is null)
            Harness.CheckEqual(0, baseline.Rows.Count, "missing file reads as an empty list");
        else
            Harness.Check(baseline.Rows.Any(row => row.Key == "fallback" && row.Value == "system fixture"),
                "the first matching fallback file supplies the effective rows");

        var rows = new[]
        {
            new CustomPhraseRow("rphrase", 150, "\u4e00\n\"quoted\"\\path", true),
            new CustomPhraseRow("rphrase", int.MaxValue, "disabled value", false),
            new CustomPhraseRow("rphrase", 150, "second at the same order", true),
            new CustomPhraseRow("rphrase", 150, "second at the same order", true),
        };
        var first = await client.SaveCustomPhrasesAsync(baseline.Revision, rows, token).ConfigureAwait(false);
        Harness.CheckEqual(SettingsStatus.Ok, first.Status, first.Error);
        Harness.Check(File.Exists(path), "first save creates the isolated user file");
        if (first.Value is not { } saved || !File.Exists(path))
            return;
        if (fallback is not null)
            Harness.CheckEqual(fallbackHash, Hash(fallback), "first user save leaves the fallback file unchanged");
        Harness.Check(saved.Revision != baseline.Revision && !saved.Noncanonical, "new revision and canonical flag");
        Harness.Check(saved.Rows.SequenceEqual(new[] { rows[1], rows[0], rows[2], rows[3] }),
            "signed order, equal-order stability and duplicate count survive");
        var read = await client.ReadCustomPhrasesAsync(token).ConfigureAwait(false);
        Harness.Check(read.Value is { } readback && readback.Rows.SequenceEqual(saved.Rows) &&
            readback.Revision == saved.Revision, "fresh v4 read confirms all saved rows");
        foreach (var row in saved.Rows)
            Console.WriteLine($"   key={row.Key} order={row.Order} enabled={row.Enabled} value={row.Value.Replace("\n", "\\n", StringComparison.Ordinal)}");
        Console.WriteLine($"   user-file exists={File.Exists(path)} sha256={Hash(path)}");

        Harness.Section("custom phrase conflicts preserve the installed user file and draft");
        string written = Hash(path);
        var staleMissing = await client.SaveCustomPhrasesAsync(baseline.Revision, [], token).ConfigureAwait(false);
        Harness.CheckEqual(SettingsStatus.Conflict, staleMissing.Status, "the previously missing user file now exists");
        Harness.CheckEqual(written, Hash(path), "missing-file conflict changed no bytes");

        var workspace = new SettingsWorkspace(endpoint);
        Harness.Check(await workspace.ReloadCustomPhrasesAsync(cancellationToken: token).ConfigureAwait(false),
            "the first editor loads its draft");
        Harness.Check(workspace.AddCustomPhrase(new CustomPhraseRow("pending", 1, "first editor", true)),
            "the first editor has unsaved changes");
        var second = await client.SaveCustomPhrasesAsync(saved.Revision,
            saved.Rows.Select(row => row with { Enabled = !row.Enabled }).ToArray(), token).ConfigureAwait(false);
        Harness.Check(second.IsOk && second.Value is { } flipped &&
            flipped.Rows.Count(row => row.Enabled) == 1 &&
            flipped.Rows.Any(row => row is { Enabled: true, Value: "disabled value" }),
            "another session flips enabled states and reads back the disabled value re-enabled");
        string secondHash = Hash(path);
        await workspace.SaveAsync(token).ConfigureAwait(false);
        Harness.Check(workspace.HasChanges && workspace.CustomPhrases?.RequiresReload == true,
            "the old draft reports conflict and stays pending");
        Harness.CheckEqual(PresentationMap.CustomPhraseConflict, workspace.CustomPhraseNotice, "conflict message");
        Harness.CheckEqual(secondHash, Hash(path), "conflict leaves the newer file's SHA-256 unchanged");
        Harness.Check(!await workspace.ReloadCustomPhrasesAsync(cancellationToken: token).ConfigureAwait(false),
            "reload needs a decision while edits are pending");
        Harness.Check(await workspace.ReloadCustomPhrasesAsync(discardEdits: true, cancellationToken: token)
            .ConfigureAwait(false) && !workspace.HasChanges, "confirmed reload adopts the fresh revision");

        Harness.Section("custom phrase invalid input, aggregate payload and noncanonical rewrite");
        await File.AppendAllTextAsync(path, "# kept until confirmed\n", token).ConfigureAwait(false);
        Harness.Check(await workspace.ReloadCustomPhrasesAsync(cancellationToken: token).ConfigureAwait(false) &&
            workspace.CustomPhrases?.Noncanonical == true, "noncanonical source is reported");
        Harness.Check(workspace.AddCustomPhrase(new CustomPhraseRow("valid", 1, "new", true)), "valid draft added");
        string noncanonicalHash = Hash(path);
        await workspace.SaveAsync(token).ConfigureAwait(false);
        Harness.CheckEqual(noncanonicalHash, Hash(path), "no rewrite before confirmation");
        Harness.Check(workspace.HasChanges, "unconfirmed rewrite retains the draft");
        var version = await client.ReadCustomPhrasesAsync(token).ConfigureAwait(false);
        if (version.Value is not { } current)
        {
            Harness.Check(false, version.Error);
            return;
        }
        foreach (var invalid in new[]
            {
                new CustomPhraseRow("a1", 1, "no digits", true),
                new CustomPhraseRow("valid", 1, "embedded\0NUL", true),
            })
        {
            var reject = await client.SaveCustomPhrasesAsync(current.Revision, [invalid], token).ConfigureAwait(false);
            Harness.CheckEqual(SettingsStatus.Invalid, reject.Status, "invalid field rejected by Host");
        }
        var oversized = await ExchangeAsync(endpoint, WireLimits.SettingsApiVersion,
            MessageType.SettingsSaveCustomPhrasesRequest, MessageType.SettingsSaveCustomPhrasesResponse,
            new byte[WireLimits.MaxSettingsPayload + 1], token).ConfigureAwait(false);
        Harness.CheckEqual(SettingsStatus.Invalid, oversized, "real Host rejects an over-bound frame before saving");
        Harness.CheckEqual(noncanonicalHash, Hash(path), "all rejections leave the bytes unchanged");
        await workspace.SaveWithCustomPhraseConfirmationAsync(true, cancellationToken: token)
            .ConfigureAwait(false);
        Harness.Check(workspace.CustomPhrases is { HasChanges: false, Noncanonical: false },
            "a confirmed save rewrites the file in canonical form");
        Harness.CheckEqual(PresentationMap.CustomPhraseSaved, workspace.CustomPhraseNotice, "the save is confirmed");
        if (workspace.CustomPhrases is { Edits.Count: > 0 } draft)
        {
            workspace.SetCustomPhrase(0, draft.Edits[0].Value with { Value = "next edit" });
            Harness.Check(workspace.HasChanges && workspace.CustomPhraseNotice.Length == 0,
                "a new edit clears the previous save confirmation");
            workspace.Discard();
            Harness.Check(!workspace.HasChanges, "discard reverts the latest edit without writing");
        }

        await CheckReplaceWaitAsync(client, path, token).ConfigureAwait(false);
        await CheckOlderClientsAsync(endpoint, token).ConfigureAwait(false);
    }

    internal static async Task CheckVersion3HostAsync(string endpoint, CancellationToken token)
    {
        Harness.Section("custom phrase v4 Settings rejects the real v3 Host");
        var client = new SettingsClient(endpoint, TimeSpan.FromSeconds(10));
        var result = await client.ReadCustomPhrasesAsync(token).ConfigureAwait(false);
        Harness.CheckEqual(SettingsStatus.VersionMismatch, result.Status, "handshake rejects v3 before a read");
        Harness.Check(result.Value is null, "no phrase data accepted");
    }

    internal static async Task CheckBusyHostAsync(string endpoint, string profile, CancellationToken token)
    {
        Harness.Section("custom phrase Busy during live composition");
        var workspace = new SettingsWorkspace(endpoint);
        string path = UserPhrasePath(profile);
        string? before = File.Exists(path) ? Hash(path) : null;
        Harness.Check(await workspace.ReloadCustomPhrasesAsync(cancellationToken: token).ConfigureAwait(false),
            "a load is allowed during an active composition");
        Harness.Check(workspace.AddCustomPhrase(new CustomPhraseRow("busy", 1, "pending until idle", true)),
            "a new phrase remains a client draft");
        var save = workspace.SaveAsync(token);
        while (!workspace.IsWaitingForHost && !save.IsCompleted)
            await Task.Delay(10, token).ConfigureAwait(false);
        Harness.Check(workspace.IsWaitingForHost, "the Host returned Busy while a composition was active");
        workspace.StopWaiting();
        await save.ConfigureAwait(false);
        Harness.Check(workspace.HasChanges && workspace.CustomPhrases?.RequiresReload == false,
            "the stopped Busy retry leaves a retryable draft");
        Harness.CheckEqual(before, File.Exists(path) ? Hash(path) : null, "Busy leaves file existence and bytes unchanged");
    }

    private static async Task CheckReplaceWaitAsync(SettingsClient client, string path, CancellationToken token)
    {
        var loaded = await client.ReadCustomPhrasesAsync(token).ConfigureAwait(false);
        if (loaded.Value is not { } original)
        {
            Harness.Check(false, loaded.Error);
            return;
        }

        Harness.Section("custom phrase replacement waits for a reader and succeeds after release");
        var requested = new[] { new CustomPhraseRow("wait", 1, "released in time", true) };
        Task<SettingsResult<CustomPhraseSnapshot>> retry;
        using (var read = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
        {
            retry = client.SaveCustomPhrasesAsync(original.Revision, requested, token);
            Harness.Check(await WaitForStagingAsync(path, retry, token).ConfigureAwait(false),
                "replacement stages bytes while the no-delete handle is open");
        }
        var success = await retry.ConfigureAwait(false);
        Harness.Check(success.IsOk && success.Value?.Rows.SequenceEqual(requested) == true,
            $"replacement succeeds after release ({success.Status} {success.Error})");
        if (success.Value is not { } current)
            return;

        Harness.Section("custom phrase replacement timeout preserves the original bytes");
        string hash = Hash(path);
        using (var read = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
        {
            var denied = await client.SaveCustomPhrasesAsync(current.Revision,
                [requested[0] with { Value = "must not replace" }], token).ConfigureAwait(false);
            Harness.CheckEqual(SettingsStatus.Error, denied.Status, "replacement fails once the wait budget is exceeded");
        }
        Harness.CheckEqual(hash, Hash(path), "bounded lock failure leaves original SHA-256 unchanged");

        Harness.Section("custom phrase edit during the replacement wait returns Conflict");
        Task<SettingsResult<CustomPhraseSnapshot>> conflict;
        var updated = Encoding.UTF8.GetBytes("wait,1=newer edit\n");
        using (var writer = new FileStream(path, FileMode.Open, FileAccess.ReadWrite, FileShare.ReadWrite))
        {
            conflict = client.SaveCustomPhrasesAsync(current.Revision,
                [requested[0] with { Value = "stale intent" }], token);
            Harness.Check(await WaitForStagingAsync(path, conflict, token).ConfigureAwait(false),
                "revision changes while a replacement is blocked");
            writer.Write(updated);
            writer.SetLength(updated.Length);
            writer.Flush(flushToDisk: true);
            var status = await conflict.ConfigureAwait(false);
            Harness.CheckEqual(SettingsStatus.Conflict, status.Status, "the retry rechecks the revision");
        }
        Harness.CheckEqual(Convert.ToHexString(SHA256.HashData(updated)), Hash(path),
            "the newer edit remains byte-for-byte intact");
        Harness.Check(!Directory.EnumerateFiles(Path.GetDirectoryName(path)!, "fusion-customphrase-*.tmp").Any(),
            "failed or conflicted replacements leave no staging files");
        Console.WriteLine($"   external-file sha256={Hash(path)}");
    }

    private static async Task<bool> WaitForStagingAsync(string path, Task save, CancellationToken token)
    {
        while (!save.IsCompleted)
        {
            if (Directory.EnumerateFiles(Path.GetDirectoryName(path)!, "fusion-customphrase-*.tmp").Any())
                return true;
            await Task.Delay(2, token).ConfigureAwait(false);
        }
        return false;
    }

    private static async Task CheckOlderClientsAsync(string endpoint, CancellationToken token)
    {
        Harness.Section("custom phrase v5 Host preserves older Settings APIs");
        for (uint api = 1; api <= 4; ++api)
        {
            Harness.CheckEqual(SettingsStatus.Ok, await ExchangeAsync(endpoint, api,
                MessageType.SettingsGetConfigRequest, MessageType.SettingsGetConfigResponse,
                SettingsCodec.EncodeGetConfig(SettingsWorkspace.GlobalUri), token).ConfigureAwait(false),
                $"v{api} can read configuration");
            if (api >= 2)
                Harness.CheckEqual(SettingsStatus.Ok, await ExchangeAsync(endpoint, api,
                    MessageType.SettingsGetImListRequest, MessageType.SettingsGetImListResponse, [], token)
                    .ConfigureAwait(false), $"v{api} can read the input-method list");
            if (api >= 3)
                Harness.CheckEqual(SettingsStatus.Ok, await ExchangeAsync(endpoint, api,
                    MessageType.SettingsListDictionariesRequest, MessageType.SettingsListDictionariesResponse, [], token)
                    .ConfigureAwait(false), $"v{api} can list dictionaries");
            var phrases = await ExchangeAsync(endpoint, api,
                MessageType.SettingsReadCustomPhrasesRequest, MessageType.SettingsReadCustomPhrasesResponse, [], token)
                .ConfigureAwait(false);
            if (api >= 4)
                Harness.CheckEqual<SettingsStatus?>(SettingsStatus.Ok, phrases,
                    $"v{api} can read custom phrases");
            else
                Harness.CheckEqual<SettingsStatus?>(null, phrases,
                    $"the phrase request is rejected after a v{api} handshake");
            Harness.CheckEqual<SettingsStatus?>(null, await ExchangeAsync(endpoint, api,
                MessageType.SettingsListQuickPhraseSetsRequest, MessageType.SettingsListQuickPhraseSetsResponse,
                [], token).ConfigureAwait(false),
                $"the quick phrase request is rejected after a v{api} handshake");
        }
    }

    private static async Task<SettingsStatus?> ExchangeAsync(string endpoint, uint api, MessageType request,
        MessageType response, byte[] data, CancellationToken token)
    {
        await using var pipe = new NamedPipeClientStream(".", endpoint, PipeDirection.InOut, PipeOptions.Asynchronous);
        await pipe.ConnectAsync(token).ConfigureAwait(false);
        await pipe.WriteAsync(Frame.Encode(MessageType.SettingsHelloRequest,
            SettingsCodec.EncodeHello(WireLimits.ProtocolVersion, api)), token).ConfigureAwait(false);
        var hello = await ReadFrameAsync(pipe, MessageType.SettingsHelloResponse, token).ConfigureAwait(false);
        if (hello is null || !SettingsCodec.TryDecodeHello(hello, out _, out _, out var serverApi,
            out var status, out _) || status != SettingsStatus.Ok || serverApi != WireLimits.SettingsApiVersion)
            throw new InvalidOperationException("The isolated test Host did not accept the Settings handshake.");
        await pipe.WriteAsync(Frame.Encode(request, data), token).ConfigureAwait(false);
        var reply = await ReadFrameAsync(pipe, response, token).ConfigureAwait(false);
        return reply is not null && SettingsCodec.TryDecodeStatus(reply, out status, out _, allowConflict: true)
            ? status : null;
    }

    private static async Task<ProtoReader?> ReadFrameAsync(Stream pipe, MessageType expected, CancellationToken token)
    {
        var header = new byte[WireLimits.HeaderSize];
        try
        {
            await pipe.ReadExactlyAsync(header, token).ConfigureAwait(false);
        }
        catch (EndOfStreamException)
        {
            return null;
        }
        if (!Frame.TryParseHeader(header, out var size, out var type) || type != expected || size < sizeof(ulong))
            return null;
        var body = new byte[size];
        await pipe.ReadExactlyAsync(body, token).ConfigureAwait(false);
        return new ProtoReader(body[sizeof(ulong)..]);
    }

    private static string UserPhrasePath(string profile) =>
        Path.Combine(profile, "User", "AppData", "Roaming", "Fcitx5", "pinyin", "customphrase");

    private static string Hash(string path)
    {
        using var stream = File.OpenRead(path);
        return Convert.ToHexString(SHA256.HashData(stream));
    }
}
