using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Pipes;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;
using Fusion.Settings.Client;
using Fusion.Settings.Ipc;
using Fusion.Settings.Model;
using Fusion.Settings.Presentation;
using Fusion.Settings.Workspace;

namespace Fusion.Settings.Tests;

internal static class QuickPhraseTests
{
    private const string FixtureText =
        "zhi\thello\n" +
        "zempty\t\"\"\n" +
        "zquote\t\"  a b  \"\n";

    private static readonly QuickPhraseEntry[] FixtureEntries =
    {
        new("zhi", "hello"),
        new("zempty", ""),
        new("zquote", "  a b  "),
    };

    internal static async Task RunAsync(string endpoint, string profile, CancellationToken token)
    {
        var client = new SettingsClient(endpoint, TimeSpan.FromSeconds(10));
        string path = UserQuickPhrasePath(profile);
        string sets = UserSetsDirectory(profile);
        string backups = BackupDirectory(profile);

        Harness.Section("quick phrase set list and draft");
        Reset(profile);
        var fixture = Encoding.UTF8.GetBytes(FixtureText)
            .Concat(new byte[] { (byte)'z', (byte)'b', (byte)'a', (byte)'d', 0xff, (byte)'\t', (byte)'x', (byte)'\n' })
            .ToArray();
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        File.WriteAllBytes(path, fixture);

        var list = await client.ListQuickPhraseSetsAsync(token).ConfigureAwait(false);
        Harness.CheckEqual(SettingsStatus.Ok, list.Status, list.Error);
        var main = list.Value?.Sets.FirstOrDefault(set => set.Name == "QuickPhrase");
        Harness.Check(main is { UserCopy: true, Toggleable: false, Entries: 3 },
            "the fixture is the user copy of the main set");
        var toggleable = list.Value?.Sets.FirstOrDefault(set => set.Toggleable && set.Installed);
        Harness.Check(toggleable is not null, "the package ships a toggleable installed set");
        foreach (var set in list.Value?.Sets ?? (IReadOnlyList<QuickPhraseSet>)[])
            Console.WriteLine($"   set={set.Name} userCopy={set.UserCopy} installed={set.Installed} enabled={set.Enabled} toggleable={set.Toggleable} entries={set.Entries}");

        var workspace = new SettingsWorkspace(endpoint);
        Harness.Check(await workspace.ReloadQuickPhrasesAsync(cancellationToken: token).ConfigureAwait(false),
            "the first read loads the main set");
        Harness.Check(workspace.QuickPhrasesLoaded && workspace.SelectedQuickPhraseSetName == "QuickPhrase",
            "the loaded page opens the main set");
        if (workspace.QuickPhrases is not { } draft)
        {
            Harness.Check(false, "the main set draft is missing");
            return;
        }

        Harness.Check(draft.Edits.Select(edit => edit.Value).SequenceEqual(FixtureEntries),
            "the draft keeps file order, the quoted value and the empty phrase");
        Harness.CheckEqual(1, draft.SkippedLines, "the invalid UTF-8 line is counted as skipped");
        Harness.Check(draft.Noncanonical, "the fixture does not match the writer's canonical form");

        Harness.Section("quick phrase edits keep the draft rules");
        Harness.Check(!workspace.AddQuickPhrase(new QuickPhraseEntry("", "value")), "an empty keyword is refused");
        Harness.Check(!workspace.AddQuickPhrase(new QuickPhraseEntry("qnew", "")), "a new empty phrase is refused");
        Harness.Check(workspace.AddQuickPhrase(new QuickPhraseEntry("qnew", "new value")), "a valid phrase is added");
        Harness.Check(!workspace.SetQuickPhrase(2, new QuickPhraseEntry("zquote", "")),
            "clearing a phrase that had content is refused");
        Harness.Check(workspace.SetQuickPhrase(1, new QuickPhraseEntry("zempty", "")),
            "an existing empty phrase record may stay empty");
        Harness.Check(workspace.RemoveQuickPhrase(0), "the first record is removed");
        Harness.Check(workspace.HasChanges, "the draft reports changes");
        workspace.Discard();
        Harness.Check(!workspace.HasChanges, "discard restores the read content without writing");

        Harness.Section("quick phrase confirmation before dropping unreadable lines");
        Harness.Check(workspace.RemoveQuickPhrase(0) &&
            workspace.AddQuickPhrase(new QuickPhraseEntry("qnew", "new value")),
            "the edit is rebuilt after the discard");
        string readHash = Hash(path);
        await workspace.SaveWithCustomPhraseConfirmationAsync(false, confirmQuickPhraseLoss: false,
            cancellationToken: token).ConfigureAwait(false);
        Harness.CheckEqual(PresentationMap.QuickPhraseSkippedWarning(1), workspace.QuickPhraseNotice,
            "the unconfirmed save asks before dropping the unreadable line");
        Harness.CheckEqual(readHash, Hash(path), "the unconfirmed save writes nothing");
        Harness.Check(workspace.HasChanges, "the unconfirmed save keeps the draft");

        await workspace.SaveWithCustomPhraseConfirmationAsync(false, confirmQuickPhraseLoss: true,
            cancellationToken: token).ConfigureAwait(false);
        Harness.CheckEqual(PresentationMap.QuickPhraseSaved, workspace.QuickPhraseNotice, "the confirmed save succeeds");
        var canonical = new QuickPhraseEntry[]
        {
            new("zempty", ""),
            new("zquote", "  a b  "),
            new("qnew", "new value"),
        };
        Harness.CheckEqual("zempty\t\"\"\nzquote\t\"  a b  \"\nqnew\t\"new value\"\n",
            Encoding.UTF8.GetString(File.ReadAllBytes(path)), "the writer emits canonical tab-separated records");
        Harness.Check(workspace.QuickPhrases is { HasChanges: false, Noncanonical: false, SkippedLines: 0 } &&
            workspace.QuickPhrases.Edits.Select(edit => edit.Value).SequenceEqual(canonical),
            "the adopted draft is the canonical content");

        Harness.Section("quick phrase conflict preserves the file and the draft");
        await File.AppendAllTextAsync(path, "external\tline\n", token).ConfigureAwait(false);
        string externalHash = Hash(path);
        Harness.Check(workspace.AddQuickPhrase(new QuickPhraseEntry("pending", "kept")),
            "a new draft entry is pending");
        await workspace.SaveAsync(token).ConfigureAwait(false);
        Harness.Check(workspace.HasChanges && workspace.QuickPhrases?.RequiresReload == true,
            "the stale save reports a conflict and keeps the draft");
        Harness.CheckEqual(PresentationMap.QuickPhraseConflict, workspace.QuickPhraseNotice, "conflict message");
        Harness.CheckEqual(externalHash, Hash(path), "the conflict leaves the newer file unchanged");
        Harness.Check(!await workspace.ReloadQuickPhrasesAsync(cancellationToken: token).ConfigureAwait(false),
            "reload needs a decision while edits are pending");
        Harness.Check(await workspace.ReloadQuickPhrasesAsync(discardEdits: true, cancellationToken: token)
                .ConfigureAwait(false) && !workspace.HasChanges,
            "the confirmed reload adopts the newer file");
        Harness.Check(workspace.QuickPhrases?.Edits.Any(edit =>
                edit.Value == new QuickPhraseEntry("external", "line")) == true,
            "the external line is read after the reload");

        Harness.Section("quick phrase locked file fails in bounded time");
        Harness.Check(workspace.AddQuickPhrase(new QuickPhraseEntry("locked", "value")),
            "a draft entry is pending");
        string lockedHash = Hash(path);
        long started = Environment.TickCount64;
        using (new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read))
        {
            await workspace.SaveAsync(token).ConfigureAwait(false);
        }
        long elapsed = Environment.TickCount64 - started;
        Harness.Check(workspace.HasChanges, "the locked save keeps the draft");
        Harness.Check(workspace.QuickPhraseNotice.StartsWith("未保存（", StringComparison.Ordinal),
            $"the locked save reports a failure ({workspace.QuickPhraseNotice})");
        Harness.CheckEqual(lockedHash, Hash(path), "the locked save changes no bytes");
        Harness.Check(elapsed < 30000, $"the locked save is bounded ({elapsed} ms)");
        Console.WriteLine($"   locked save elapsed={elapsed} ms");
        workspace.Discard();

        Harness.Section("quick phrase restore, backups and retention");
        File.WriteAllBytes(path, Encoding.UTF8.GetBytes(FixtureText));
        Harness.Check(await workspace.ReloadQuickPhrasesAsync(cancellationToken: token).ConfigureAwait(false),
            "the restored fixture reloads");
        Harness.Check(await workspace.RestoreQuickPhraseSetAsync(token).ConfigureAwait(false), "restore succeeds");
        Harness.CheckEqual(PresentationMap.QuickPhraseRestored, workspace.QuickPhraseNotice, "restore message");
        Harness.Check(!File.Exists(path), "restore removes the user copy");
        var backupFiles = Directory.GetFiles(backups, "QuickPhrase.*.bak");
        Harness.CheckEqual(1, backupFiles.Length, "restore writes one backup");
        if (backupFiles.Length == 1)
        {
            Harness.CheckEqual(Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(FixtureText))),
                Hash(backupFiles[0]), "the backup holds the removed bytes");
            Console.WriteLine($"   backup={backupFiles[0]}");
        }

        for (int round = 1; round <= 5; ++round)
        {
            File.WriteAllBytes(path, Encoding.UTF8.GetBytes(FixtureText));
            Harness.Check(await workspace.ReloadQuickPhrasesAsync(cancellationToken: token).ConfigureAwait(false),
                $"round {round}: the user copy reloads");
            Harness.Check(await workspace.RestoreQuickPhraseSetAsync(token).ConfigureAwait(false),
                $"round {round}: restore succeeds");
        }
        Harness.CheckEqual(5, Directory.GetFiles(backups, "QuickPhrase.*.bak").Length,
            "only the newest five backups are kept");

        Harness.Section("quick phrase backup retention stays with the exact set");
        Directory.CreateDirectory(sets);
        string fooPath = Path.Combine(sets, "foo.mb");
        string fooBarPath = Path.Combine(sets, "foo.bar.mb");
        for (int round = 1; round <= 5; ++round)
        {
            File.WriteAllBytes(fooBarPath, Encoding.UTF8.GetBytes("qb\tb\n"));
            Harness.Check(await workspace.ReloadQuickPhrasesAsync(discardEdits: true, cancellationToken: token)
                .ConfigureAwait(false), $"round {round}: the list finds foo.bar");
            Harness.Check(await workspace.OpenQuickPhraseSetAsync("foo.bar", discardEdits: true,
                cancellationToken: token).ConfigureAwait(false), $"round {round}: foo.bar opens");
            Harness.Check(await workspace.RestoreQuickPhraseSetAsync(token).ConfigureAwait(false),
                $"round {round}: foo.bar restores");
        }
        Harness.CheckEqual(5, CountBackups(backups, "foo.bar"), "foo.bar keeps five backups");
        File.WriteAllBytes(fooPath, Encoding.UTF8.GetBytes("qa\ta\n"));
        Harness.Check(await workspace.ReloadQuickPhrasesAsync(discardEdits: true, cancellationToken: token)
            .ConfigureAwait(false), "the list finds foo");
        Harness.Check(await workspace.OpenQuickPhraseSetAsync("foo", discardEdits: true,
            cancellationToken: token).ConfigureAwait(false), "foo opens");
        Harness.Check(await workspace.RestoreQuickPhraseSetAsync(token).ConfigureAwait(false), "foo restores");
        Harness.CheckEqual(1, CountBackups(backups, "foo"), "foo keeps its new backup");
        Harness.CheckEqual(5, CountBackups(backups, "foo.bar"),
            "foo's pruning leaves a same-prefix set's backups alone");

        Harness.Section("quick phrase enable and disable");
        if (toggleable is not null)
        {
            Harness.Check(await workspace.SetQuickPhraseSetEnabledAsync(toggleable.Name, false, token)
                .ConfigureAwait(false), "the installed set can be disabled");
            Harness.CheckEqual(PresentationMap.QuickPhraseDisabled(toggleable.Name), workspace.QuickPhraseNotice,
                "the disabled notice names the set");
            var reloaded = workspace.QuickPhraseSets?.Sets.FirstOrDefault(set => set.Name == toggleable.Name);
            Harness.Check(reloaded is { Enabled: false }, "the list reports the set disabled");
            Harness.Check(Directory.Exists(sets) ? Directory.GetFiles(sets, "*.disable").Length == 1 : false,
                "one user disable marker exists");
            Harness.Check(await workspace.SetQuickPhraseSetEnabledAsync(toggleable.Name, true, token)
                .ConfigureAwait(false), "the installed set can be enabled again");
            Harness.CheckEqual(PresentationMap.QuickPhraseEnabled(toggleable.Name), workspace.QuickPhraseNotice,
                "the enabled notice names the set");
            Harness.Check(!Directory.Exists(sets) || Directory.GetFiles(sets, "*.disable").Length == 0,
                "the disable marker is removed");
        }

        Harness.Section("quick phrase invalid names and input bounds");
        var unknown = await client.ReadQuickPhraseSetAsync("no-such-set", token).ConfigureAwait(false);
        Harness.CheckEqual(SettingsStatus.Invalid, unknown.Status, "an unknown set is refused");
        Harness.Check(!await workspace.SetQuickPhraseSetEnabledAsync("QuickPhrase", false, token)
                .ConfigureAwait(false) &&
            workspace.QuickPhraseNotice.StartsWith("未完成（", StringComparison.Ordinal),
            "the main set has no disable marker to toggle");
        var tooMany = Enumerable.Repeat(new QuickPhraseEntry("k", "v"),
            WireLimits.MaxQuickPhraseEntries + 1).ToArray();
        var rejected = await client.SaveQuickPhraseSetAsync("QuickPhrase",
            new string('a', WireLimits.QuickPhraseRevisionLength), tooMany, token).ConfigureAwait(false);
        Harness.CheckEqual(SettingsStatus.Invalid, rejected.Status,
            "the client refuses more entries than the bound");
        var oversized = await ExchangeStatusAsync(endpoint, WireLimits.SettingsApiVersion,
            MessageType.SettingsSaveQuickPhraseSetRequest, MessageType.SettingsSaveQuickPhraseSetResponse,
            new byte[WireLimits.MaxQuickPhrasePayload + 1], token).ConfigureAwait(false);
        Harness.CheckEqual<SettingsStatus?>(SettingsStatus.Invalid, oversized,
            "the Host rejects an over-bound frame before saving");
        Harness.Check(!File.Exists(path), "the rejected requests write nothing");

        Harness.Section("quick phrase failed set switch keeps the open set");
        string bigPath = Path.Combine(sets, "big.mb");
        File.WriteAllText(bigPath, "big\t" + new string('x', 9000) + "\n");
        Harness.Check(await workspace.ReloadQuickPhrasesAsync(discardEdits: true, cancellationToken: token)
            .ConfigureAwait(false), "the list finds the oversized set");
        string? openName = workspace.SelectedQuickPhraseSetName;
        var openDraft = workspace.QuickPhrases;
        Harness.Check(openName is not null && openDraft is not null, "a set is open before the switch");
        Harness.Check(!await workspace.OpenQuickPhraseSetAsync("big", cancellationToken: token)
            .ConfigureAwait(false), "a set that cannot be read is not opened");
        Harness.CheckEqual(openName, workspace.SelectedQuickPhraseSetName,
            "the failed switch keeps the open set's name");
        Harness.Check(ReferenceEquals(openDraft, workspace.QuickPhrases),
            "the failed switch keeps the open draft");
        Harness.Check(workspace.QuickPhraseNotice.StartsWith("无法加载快捷短语", StringComparison.Ordinal),
            $"the failed switch reports the load failure ({workspace.QuickPhraseNotice})");
        File.Delete(bigPath);

        await CheckOlderClientsAsync(endpoint, token).ConfigureAwait(false);
    }

    internal static async Task CheckVersion4HostAsync(string endpoint, CancellationToken token)
    {
        Harness.Section("quick phrase v5 Settings rejects the real v4 Host");
        var (status, serverApi) = await HandshakeAsync(endpoint, 4, token).ConfigureAwait(false);
        Harness.CheckEqual(SettingsStatus.Ok, status, "the real v4 Host accepts a v4 handshake");
        Harness.CheckEqual(4u, serverApi, "the real Host's newest settings API is 4");
        var (refused, _) = await HandshakeAsync(endpoint, 5, token).ConfigureAwait(false);
        Harness.CheckEqual(SettingsStatus.VersionMismatch, refused, "the v4 Host refuses a v5 handshake");
        var client = new SettingsClient(endpoint, TimeSpan.FromSeconds(10));
        var list = await client.ListQuickPhraseSetsAsync(token).ConfigureAwait(false);
        Harness.CheckEqual(SettingsStatus.VersionMismatch, list.Status,
            "the v7 client is refused before it sends a request");
        Harness.Check(list.Value is null, "no quick phrase data is accepted from a v4 Host");
    }

    private static async Task CheckOlderClientsAsync(string endpoint, CancellationToken token)
    {
        Harness.Section("quick phrase v7 Host preserves older Settings APIs");
        Harness.CheckEqual<SettingsStatus?>(null, await ExchangeStatusAsync(endpoint, 6,
            MessageType.SettingsSavePersonalDataRequest, MessageType.SettingsSavePersonalDataResponse, [], token)
            .ConfigureAwait(false), "v6 cannot request a live backup");
        Harness.CheckEqual<SettingsStatus?>(null, await ExchangeStatusAsync(endpoint, 6,
            MessageType.SettingsSearchWordsRequest, MessageType.SettingsSearchWordsResponse, [], token)
            .ConfigureAwait(false), "v6 cannot request learned words");
        Harness.CheckEqual<SettingsStatus?>(null, await ExchangeStatusAsync(endpoint, 6,
            MessageType.SettingsEditWordRequest, MessageType.SettingsEditWordResponse, [], token)
            .ConfigureAwait(false), "v6 cannot edit learned words");
        foreach (var uri in new[] { ApplicationCodec.PolicyUri, ApplicationCodec.RecentUri })
            Harness.CheckEqual<SettingsStatus?>(null, await ExchangeStatusAsync(endpoint,
                WireLimits.QuickPhraseApiVersion, MessageType.SettingsGetConfigRequest,
                MessageType.SettingsGetConfigResponse, SettingsCodec.EncodeGetConfig(uri), token)
                .ConfigureAwait(false), "v5 cannot request v6 application data");
        Harness.CheckEqual<SettingsStatus?>(SettingsStatus.Ok, await ExchangeStatusAsync(endpoint,
            WireLimits.QuickPhraseApiVersion, MessageType.SettingsListQuickPhraseSetsRequest,
            MessageType.SettingsListQuickPhraseSetsResponse, [], token).ConfigureAwait(false),
            "v5 can still list quick phrase sets");
        for (uint api = 1; api <= 4; ++api)
        {
            Harness.CheckEqual(SettingsStatus.Ok, await ExchangeStatusAsync(endpoint, api,
                MessageType.SettingsGetConfigRequest, MessageType.SettingsGetConfigResponse,
                SettingsCodec.EncodeGetConfig(SettingsWorkspace.GlobalUri), token).ConfigureAwait(false),
                $"v{api} can read configuration");
            if (api >= 2)
                Harness.CheckEqual(SettingsStatus.Ok, await ExchangeStatusAsync(endpoint, api,
                    MessageType.SettingsGetImListRequest, MessageType.SettingsGetImListResponse, [], token)
                    .ConfigureAwait(false), $"v{api} can read the input-method list");
            if (api >= 3)
                Harness.CheckEqual(SettingsStatus.Ok, await ExchangeStatusAsync(endpoint, api,
                    MessageType.SettingsListDictionariesRequest, MessageType.SettingsListDictionariesResponse, [], token)
                    .ConfigureAwait(false), $"v{api} can list dictionaries");
            var phrases = await ExchangeStatusAsync(endpoint, api,
                MessageType.SettingsReadCustomPhrasesRequest, MessageType.SettingsReadCustomPhrasesResponse, [], token)
                .ConfigureAwait(false);
            if (api >= 4)
                Harness.CheckEqual<SettingsStatus?>(SettingsStatus.Ok, phrases,
                    $"v{api} can read custom phrases");
            else
                Harness.CheckEqual<SettingsStatus?>(null, phrases,
                    $"the phrase request is rejected after a v{api} handshake");
            Harness.CheckEqual<SettingsStatus?>(null, await ExchangeStatusAsync(endpoint, api,
                MessageType.SettingsListQuickPhraseSetsRequest, MessageType.SettingsListQuickPhraseSetsResponse,
                [], token).ConfigureAwait(false),
                $"the quick phrase request is rejected after a v{api} handshake");
        }
    }

    private static async Task<(SettingsStatus? Status, uint Api)> HandshakeAsync(string endpoint, uint api,
        CancellationToken token)
    {
        await using var pipe = new NamedPipeClientStream(".", endpoint, PipeDirection.InOut, PipeOptions.Asynchronous);
        await pipe.ConnectAsync(token).ConfigureAwait(false);
        await pipe.WriteAsync(Frame.Encode(MessageType.SettingsHelloRequest,
            SettingsCodec.EncodeHello(WireLimits.ProtocolVersion, api)), token).ConfigureAwait(false);
        var hello = await ReadFrameAsync(pipe, MessageType.SettingsHelloResponse, token).ConfigureAwait(false);
        return hello is not null &&
            SettingsCodec.TryDecodeHello(hello, out _, out _, out var serverApi, out var status, out _)
            ? (status, serverApi)
            : (null, 0);
    }

    private static async Task<SettingsStatus?> ExchangeStatusAsync(string endpoint, uint api, MessageType request,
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
        return reply is not null &&
            SettingsCodec.TryDecodeStatus(reply, out status, out _, allowConflict: true)
            ? status
            : null;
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

    private static void Reset(string profile)
    {
        string path = UserQuickPhrasePath(profile);
        if (File.Exists(path))
            File.Delete(path);
        string sets = UserSetsDirectory(profile);
        if (Directory.Exists(sets))
            Directory.Delete(sets, recursive: true);
        string backups = BackupDirectory(profile);
        if (Directory.Exists(backups))
            Directory.Delete(backups, recursive: true);
    }

    // Fcitx's Windows StandardPaths puts the user PkgData under %APPDATA%\fcitx5
    // (StandardPathsType::PkgData, package "fcitx5"); the Settings backup root uses
    // %LOCALAPPDATA%, as the Host itself resolves it.
    private static string UserRoot(string profile) =>
        Path.Combine(profile, "User", "AppData", "Roaming", "fcitx5");

    private static string UserQuickPhrasePath(string profile) =>
        Path.Combine(UserRoot(profile), "data", "QuickPhrase.mb");

    private static string UserSetsDirectory(string profile) =>
        Path.Combine(UserRoot(profile), "data", "quickphrase.d");

    private static string BackupDirectory(string profile) =>
        Path.Combine(profile, "AppData", "Local", "fusion-settings", "backups", "quickphrase");

    private static int CountBackups(string directory, string set)
    {
        if (!Directory.Exists(directory))
            return 0;
        var pattern = "^" + Regex.Escape(set) + @"\.\d{8}-\d{6}-\d{3}(?:-\d+)?\.bak$";
        return Directory.GetFiles(directory)
            .Count(file => Regex.IsMatch(Path.GetFileName(file), pattern));
    }

    private static string Hash(string path)
    {
        using var stream = File.OpenRead(path);
        return Convert.ToHexString(SHA256.HashData(stream));
    }
}
