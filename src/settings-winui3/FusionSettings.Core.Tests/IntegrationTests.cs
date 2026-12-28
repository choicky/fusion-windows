using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO.Pipes;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Fusion.Settings.Client;
using Fusion.Settings.Ipc;
using Fusion.Settings.Model;

namespace Fusion.Settings.Tests;

/// <summary>
/// Checks against a real Host over a real named pipe.
/// </summary>
/// <remarks>
/// The endpoint is supplied by the caller, exactly as the existing Stage 4A integration
/// mode requires: a test process cannot isolate a Host it did not start, and connecting
/// to the installed product Host would write to the user's live configuration. Without
/// an explicit endpoint these checks skip rather than fall back.
/// </remarks>
internal static class IntegrationTests
{
    private static async Task CheckTraditionalAsync(SettingsClient client, CancellationToken token)
    {
        var output = await client.GetConfigAsync(TraditionalOutput.Uri, token);
        var baseline = output.IsOk ? TraditionalOutput.Read(output.Value!.Values) : null;
        Harness.Check(baseline is { Enabled: false, Profile: 0, Problem.Length: 0, Profiles.Length: 4 },
            "traditional output defaults and package data");
        if (baseline is { Problem.Length: 0 })
        {
            var current = baseline;
            for (int index = 0; index < current.Profiles.Length; index++)
            {
                current.Enabled = true;
                current.Profile = index;
                var reply = await client.SetConfigAsync(TraditionalOutput.Uri, current.Update(), token);
                Harness.Check(reply.IsOk && TraditionalOutput.Read(reply.Value!.Values) is
                    { Enabled: true, Problem.Length: 0 } saved && saved.Profile == index,
                    "packaged standard validates and activates");
                if (!reply.IsOk)
                    break;
                current = TraditionalOutput.Read(reply.Value!.Values)!;
            }
            var stale = await client.SetConfigAsync(TraditionalOutput.Uri, baseline.Update(), token);
            Harness.Check(stale.Status == SettingsStatus.Conflict, "stale traditional switch cannot overwrite");
            current.Enabled = false;
            current.Profile = 0;
            var reset = await client.SetConfigAsync(TraditionalOutput.Uri, current.Update(), token);
            Harness.Check(reset.IsOk && reset.Value!.Values.Equals(output.Value!.Values), "restore output defaults");
        }
    }

    public static async Task RunAsync()
    {
        var configured = Environment.GetEnvironmentVariable("FUSION_SETTINGS_TEST_PIPE");
        if (string.IsNullOrWhiteSpace(configured))
        {
            Harness.Section("integration: SKIPPED (FUSION_SETTINGS_TEST_PIPE is not set)");
            Console.WriteLine("   the production endpoint is never used");
            return;
        }

        var endpoint = PipeEndpoint.Normalize(configured);
        if (endpoint is null)
        {
            throw new InvalidOperationException("FUSION_SETTINGS_TEST_PIPE is not a single pipe name");
        }

        if (PipeEndpoint.IsProduction(endpoint))
        {
            throw new InvalidOperationException(
                "FUSION_SETTINGS_TEST_PIPE names the production endpoint; refusing to touch it");
        }

        Harness.Section($"integration: real Host on {endpoint}");
        var client = new SettingsClient(endpoint, TimeSpan.FromSeconds(10));
        using var cancellation = new CancellationTokenSource(TimeSpan.FromSeconds(60));

        await CheckTraditionalAsync(client, cancellation.Token);
        var apps = await client.GetConfigAsync(ApplicationCodec.PolicyUri, cancellation.Token)
            .ConfigureAwait(false);
        Harness.Check(apps.IsOk && ApplicationCodec.TryPolicy(apps.Value!.Values, out var initial)
            && initial is { Enabled: true, FirstOnly: false }, "application policy defaults");
        Harness.Check(apps.Value?.FindRootOption("Rules")?.Properties.TryGet("BuiltIn",
                out var presets) == true && presets.TryGet("conhost.exe", out var terminal)
                && terminal.Scalar == "English", "Host supplies built-in defaults outside user rows");
        var recent = await client.GetConfigAsync(ApplicationCodec.RecentUri, cancellation.Token)
            .ConfigureAwait(false);
        Harness.Check(recent.IsOk && ApplicationCodec.TryRecent(recent.Value!.Values, out _),
            "recent list uses the read-only API 6 snapshot");
        var sample = ApplicationCodec.Encode(new(true, true, new Dictionary<string, ApplicationState>
        {
            ["conhost.exe"] = ApplicationState.Disabled,
            ["Editor.exe"] = ApplicationState.Chinese
        }));
        var secondClient = new SettingsClient(endpoint);
        var baselineApps = await secondClient.GetConfigAsync(ApplicationCodec.PolicyUri, cancellation.Token);
        Harness.Check(baselineApps.IsOk && baselineApps.Value!.Values.Equals(apps.Value!.Values), "same baseline");
        var saved = await client.SetConfigAsync(ApplicationCodec.PolicyUri,
            ApplicationCodec.Update(apps.Value!.Values, sample), cancellation.Token)
            .ConfigureAwait(false);
        Harness.Check(saved.IsOk && saved.Value!.Values.Equals(sample), "application rules round trip");
        var invalid = await client.SetConfigAsync(ApplicationCodec.RecentUri, sample, cancellation.Token)
            .ConfigureAwait(false);
        Harness.CheckEqual(SettingsStatus.Invalid, invalid.Status, "recent applications are read-only");
        if (apps.IsOk)
        {
            var stale = await secondClient.SetConfigAsync(ApplicationCodec.PolicyUri,
                ApplicationCodec.Update(baselineApps.Value!.Values, apps.Value!.Values), cancellation.Token);
            Harness.CheckEqual(SettingsStatus.Conflict, stale.Status, "stale replacement refused");
            var fresh = await secondClient.GetConfigAsync(ApplicationCodec.PolicyUri, cancellation.Token);
            Harness.Check(fresh.IsOk && fresh.Value!.Values.Equals(sample), "first save preserved");
            var recased = ApplicationCodec.Encode(new(true, true, new Dictionary<string, ApplicationState>
            {
                ["editor.EXE"] = ApplicationState.Chinese,
                ["conhost.exe"] = ApplicationState.Disabled
            }));
            var same = await secondClient.SetConfigAsync(ApplicationCodec.PolicyUri,
                ApplicationCodec.Update(recased, sample), cancellation.Token);
            Harness.Check(same.IsOk, "same meaning in another order and case");
            var restoredApps = await secondClient.SetConfigAsync(ApplicationCodec.PolicyUri,
                ApplicationCodec.Update(fresh.Value!.Values, apps.Value!.Values), cancellation.Token)
                .ConfigureAwait(false);
            Harness.Check(restoredApps.IsOk, "restore isolated policy");
        }
        await ApplicationTests.RunAsync(endpoint, cancellation.Token);
        Harness.Check(!ApplicationCodec.TryRecent(SettingsValue.Map(("1", SettingsValue.Text("a.exe"))),
            out _), "a gap in the recent list is invalid");
        Harness.Check(!ApplicationCodec.TryPolicy(SettingsValue.EmptyMap(), out _),
            "an incomplete policy is invalid");

        var pinyinUri = "fcitx://config/inputmethod/pinyin";
        var first = await client.GetConfigAsync(pinyinUri, cancellation.Token).ConfigureAwait(false);
        Harness.CheckEqual(SettingsStatus.Ok, first.Status, "GetConfig succeeds");
        if (!first.IsOk)
        {
            Console.WriteLine($"   Host said: {first.Error}");
            return;
        }

        var snapshot = first.Value!;
        Harness.Check(snapshot.Types.Count >= 2, "the reply carries the schema types");
        Harness.CheckEqual("PinyinEngineConfig", snapshot.Types[0].Name, "the root type is the engine config");
        Harness.Check(snapshot.FindOption("PrevPage") is not null, "PrevPage is described");

        var prevPage = KeyBindingList.FromValue(snapshot.Values.Children["PrevPage"]);
        Harness.CheckEqual(4, prevPage.Count, "PrevPage arrives with four bindings");
        Harness.CheckEqual("minus", prevPage[0].ToString(), "and they are in official order");

        Harness.Section("integration: incarnation fencing and a stable Host");
        var second = await client.GetConfigAsync(pinyinUri, cancellation.Token).ConfigureAwait(false);
        Harness.CheckEqual(first.HostIncarnation, second.HostIncarnation,
            "two connections report the same Host incarnation");

        Harness.Section("integration: no-change save sends nothing");
        var draft = SettingsDraft.FromSnapshot(ConfigIdentity.ForUri(pinyinUri), snapshot);
        Harness.Check(!draft.HasChanges, "a fresh draft over the live state has no changes");
        Harness.CheckEqual(0, draft.BuildChangeSet().Children.Count,
            "so there is no request to send (and no setter runs)");

        Harness.Section("integration: read, apply, read back");
        var pageSizeOption = snapshot.FindRootOption("PageSize");
        Harness.Check(pageSizeOption is not null, "PageSize is in the root schema");
        var original = snapshot.Values.Children["PageSize"].Scalar;
        var minimum = pageSizeOption!.IntMinimum ?? 1;
        var maximum = pageSizeOption.IntMaximum ?? 10;
        var target = int.TryParse(original, out var parsed) && parsed + 1 <= maximum
            ? (parsed + 1).ToString(System.Globalization.CultureInfo.InvariantCulture)
            : minimum.ToString(System.Globalization.CultureInfo.InvariantCulture);

        Harness.Check(draft.TrySet(snapshot, "PageSize", SettingsValue.Text(target)),
            "the edit is accepted");
        var apply = await client.SetConfigAsync(pinyinUri, draft.BuildChangeSet(), cancellation.Token)
            .ConfigureAwait(false);
        Harness.CheckEqual(SettingsStatus.Ok, apply.Status, "SetConfig succeeds");
        if (apply.IsOk)
        {
            draft.AdoptConfirmed(apply.Value!);
            Harness.CheckEqual(target, apply.Value!.Values.Children["PageSize"].Scalar,
                "the Host's reply carries the new value");
            Harness.Check(!draft.HasChanges, "and the draft is clean afterwards");

            var reread = await client.GetConfigAsync(pinyinUri, cancellation.Token).ConfigureAwait(false);
            Harness.CheckEqual(target, reread.Value!.Values.Children["PageSize"].Scalar,
                "a fresh read confirms the value persisted");

            // Restore, so a reused isolated Host is left as it was found.
            var restore = SettingsDraft.FromSnapshot(ConfigIdentity.ForUri(pinyinUri), reread.Value!);
            restore.TrySet(reread.Value!, "PageSize", SettingsValue.Text(original));
            var restored = await client.SetConfigAsync(pinyinUri, restore.BuildChangeSet(),
                                                       cancellation.Token).ConfigureAwait(false);
            Harness.CheckEqual(SettingsStatus.Ok, restored.Status, "the original value is restored");
        }

        Harness.Section("integration: a key list round trips through the Host");
        var current = await client.GetConfigAsync(pinyinUri, cancellation.Token).ConfigureAwait(false);
        var currentList = KeyBindingList.FromValue(current.Value!.Values.Children["PrevPage"]);
        var edited = currentList.Clone();
        if (edited.Count > 1)
        {
            edited.RemoveAt(edited.Count - 1);
        }
        else
        {
            edited.Add(KeyChord.Parse("Left")!);
        }

        var keyDraft = SettingsDraft.FromSnapshot(ConfigIdentity.ForUri(pinyinUri), current.Value!);
        Harness.Check(keyDraft.TrySet(current.Value!, "PrevPage", edited.ToValue()),
            "the key list edit is accepted");
        var keyApply = await client.SetConfigAsync(pinyinUri, keyDraft.BuildChangeSet(),
                                                   cancellation.Token).ConfigureAwait(false);
        Harness.CheckEqual(SettingsStatus.Ok, keyApply.Status, "the key list applies");
        if (keyApply.IsOk)
        {
            var after = KeyBindingList.FromValue(keyApply.Value!.Values.Children["PrevPage"]);
            Harness.CheckEqual(edited.Count, after.Count, "the list kept its length");
            Harness.CheckEqual(edited[0].ToString(), after[0].ToString(), "and its first binding");

            var undo = SettingsDraft.FromSnapshot(ConfigIdentity.ForUri(pinyinUri), keyApply.Value!);
            undo.TrySet(keyApply.Value!, "PrevPage", currentList.ToValue());
            var undone = await client.SetConfigAsync(pinyinUri, undo.BuildChangeSet(),
                                                     cancellation.Token).ConfigureAwait(false);
            Harness.CheckEqual(SettingsStatus.Ok, undone.Status, "the original list is restored");
        }

        Harness.Section("integration: the two views share one configuration");
        var shuangpin = await client.GetConfigAsync("fcitx://config/inputmethod/shuangpin",
                                                    cancellation.Token).ConfigureAwait(false);
        Harness.CheckEqual(SettingsStatus.Ok, shuangpin.Status, "the shuangpin view is readable");
        if (shuangpin.IsOk)
        {
            Harness.CheckEqual(current.Value!.Values.Children.Count,
                shuangpin.Value!.Values.Children.Count,
                "both views return the same value tree");
            Harness.Check(shuangpin.Value.SchemaOptionNames.Contains("ShuangpinProfile"),
                "the shuangpin view describes ShuangpinProfile");
            Harness.Check(!current.Value.SchemaOptionNames.Contains("ShuangpinProfile"),
                "the pinyin view does not, so it cannot write it");
            Harness.CheckEqual(
                ConfigIdentity.ForUri(pinyinUri).Id,
                ConfigIdentity.ForUri("fcitx://config/inputmethod/shuangpin").Id,
                "and both map to one draft identity");
        }

        Harness.Section("integration: input-method list and selection");
        var list = await client.GetImListAsync(cancellation.Token).ConfigureAwait(false);
        Harness.CheckEqual(SettingsStatus.Ok, list.Status, "GetImList succeeds");
        if (list.IsOk)
        {
            Harness.Check(list.Value!.Enabled.Count > 0, "the group has at least one method");
            Harness.CheckEqual(list.Value.Enabled[0], list.Value.Active,
                "Items/0 is the active method");
            Harness.Check(list.Value.Available.Contains("pinyin"), "pinyin is available");
            Harness.CheckEqual(list.Value.Active, list.Value.Enabled[0],
                "the active method is the first enabled one");
        }

        var selection = await client.GetSelectionAsync(cancellation.Token).ConfigureAwait(false);
        Harness.CheckEqual(SettingsStatus.Ok, selection.Status, "GetSelection succeeds");
        if (selection.IsOk)
        {
            Harness.Check(selection.Value!.Available.Contains("pinyin"), "pinyin can be selected");
        }

        Harness.Section("integration: an unknown URI is refused by the Host, not guessed");
        var unknown = await client.GetConfigAsync("fcitx://config/addon/does-not-exist",
                                                   cancellation.Token).ConfigureAwait(false);
        Harness.Check(unknown.Status is SettingsStatus.Invalid or SettingsStatus.Unsupported,
            "the Host reports an invalid or unsupported URI");
        Harness.Check(unknown.Error.Length > 0, "with an explanation");

        Harness.Section("integration: raw cross-language transport 10/11/12/13/15 refusal and 14 success");
        await VerifyTransportVersionsAsync(endpoint, cancellation.Token).ConfigureAwait(false);
    }

    private static async Task VerifyTransportVersionsAsync(string endpoint, CancellationToken token)
    {
        foreach (var offered in new uint[] { 10u, 11u, 12u, 13u, WireLimits.ProtocolVersion + 1 })
        {
            using var pipe = new NamedPipeClientStream(".", endpoint, PipeDirection.InOut,
                                                       PipeOptions.None);
            pipe.Connect(5000);
            await WriteFrameAsync(pipe, (byte)MessageType.SettingsHelloRequest,
                EncodeSettingsHello(offered, WireLimits.SettingsApiVersion), token).ConfigureAwait(false);
            var (type, payload) = await ReadFrameAsync(pipe, token).ConfigureAwait(false);
            Harness.Check(type == (byte)MessageType.SettingsHelloResponse,
                $"raw SettingsHello({offered}) receives a SettingsHelloResponse");
            Harness.Check(BinaryPrimitives.ReadUInt32LittleEndian(payload.AsSpan(8, 4)) == 0u,
                $"raw SettingsHello({offered}) to the C++ Host returns version field 0");
            Harness.Check(BinaryPrimitives.ReadUInt64LittleEndian(payload.AsSpan(12, 8)) == 0UL,
                $"raw SettingsHello({offered}) to the C++ Host returns session 0");
            Harness.CheckEqual(7u, BinaryPrimitives.ReadUInt32LittleEndian(payload.AsSpan(20, 4)),
                $"raw SettingsHello({offered}) still reports settings API 7");
            Harness.CheckEqual((byte)SettingsStatus.VersionMismatch, payload[24],
                $"raw SettingsHello({offered}) status is VersionMismatch");
        }

        using (var pipe = new NamedPipeClientStream(".", endpoint, PipeDirection.InOut,
                                                    PipeOptions.None))
        {
            pipe.Connect(5000);
            await WriteFrameAsync(pipe, (byte)MessageType.SettingsHelloRequest,
                EncodeSettingsHello(WireLimits.ProtocolVersion, WireLimits.SettingsApiVersion), token)
                .ConfigureAwait(false);
            var (type, payload) = await ReadFrameAsync(pipe, token).ConfigureAwait(false);
            Harness.Check(type == (byte)MessageType.SettingsHelloResponse &&
                BinaryPrimitives.ReadUInt32LittleEndian(payload.AsSpan(8, 4)) == WireLimits.ProtocolVersion,
                "raw C# SettingsHello(14, 7) succeeds against the C++ v14 Host");
            Harness.CheckEqual(7u, BinaryPrimitives.ReadUInt32LittleEndian(payload.AsSpan(20, 4)),
                "matching raw handshake reports settings API 7");
            Harness.CheckEqual((byte)SettingsStatus.Ok, payload[24], "matching raw handshake status Ok");
        }

        var after = await new SettingsClient(endpoint, TimeSpan.FromSeconds(10))
            .GetSelectionAsync(token).ConfigureAwait(false);
        Harness.CheckEqual(SettingsStatus.Ok, after.Status,
            "refused raw cross-language clients leave the C++ Host serving matching v14 clients");
    }

    private static byte[] EncodeSettingsHello(uint protocol, uint api)
    {
        var body = new byte[8];
        BinaryPrimitives.WriteUInt32LittleEndian(body.AsSpan(0, 4), protocol);
        BinaryPrimitives.WriteUInt32LittleEndian(body.AsSpan(4, 4), api);
        return body;
    }

    private static async Task WriteFrameAsync(NamedPipeClientStream pipe, byte type, byte[] body,
                                              CancellationToken token)
    {
        var header = new byte[5];
        BinaryPrimitives.WriteUInt32LittleEndian(header.AsSpan(0, 4), (uint)body.Length);
        header[4] = type;
        await pipe.WriteAsync(header.AsMemory(), token).ConfigureAwait(false);
        await pipe.WriteAsync(body.AsMemory(), token).ConfigureAwait(false);
    }

    private static async Task<(byte Type, byte[] Payload)> ReadFrameAsync(
        NamedPipeClientStream pipe, CancellationToken token)
    {
        var header = new byte[5];
        await pipe.ReadExactlyAsync(header.AsMemory(), token).ConfigureAwait(false);
        var length = BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(0, 4));
        Harness.Check(length <= WireLimits.MaxMessagePayload, "raw response frame within bound");
        var payload = new byte[length];
        await pipe.ReadExactlyAsync(payload.AsMemory(), token).ConfigureAwait(false);
        return (header[4], payload);
    }
}
