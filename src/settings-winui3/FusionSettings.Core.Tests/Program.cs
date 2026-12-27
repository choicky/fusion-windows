using System;
using System.Threading;
using System.Threading.Tasks;
using Fusion.Settings.Client;

namespace Fusion.Settings.Tests;

internal static class Program
{
    private static async Task<int> Main(string[] args)
    {
        Console.WriteLine("Fusion settings client core — focused checks");
        Console.WriteLine();

        if (args is ["--export-option-inventory", var destination])
        {
            if (!TryIsolatedEndpoint(out var endpoint))
            {
                Console.Error.WriteLine("Set FUSION_SETTINGS_TEST_PIPE to the isolated package Host.");
                return 2;
            }
            await OptionInventoryTests.ExportAsync(endpoint, destination).ConfigureAwait(false);
            return 0;
        }

        if (args is ["--online-dictionary", var catalogDir, var repository, var tag, var productVersion, var tempRoot] && Version.TryParse(productVersion, out var version))
        {
            if (!TryIsolatedEndpoint(out var endpoint))
            {
                Console.Error.WriteLine("Set FUSION_SETTINGS_TEST_PIPE to the writable isolated Host.");
                return 2;
            }
            await OnlineDictionaryTests.RunAsync(endpoint, catalogDir, repository, tag, version, tempRoot).ConfigureAwait(false);
            return Harness.Report();
        }

        if (args is ["--phrases-only"] or ["--phrases-v3"] or ["--phrase-busy"]
            or ["--quick-phrases"] or ["--quick-phrases-v4"])
        {
            if (!TryIsolatedEndpoint(out var endpoint) ||
                Environment.GetEnvironmentVariable("FUSION_SETTINGS_GLOBAL_PROFILE") is not { Length: > 0 } profile)
                return 2;
            using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(120));
            if (args[0] == "--phrases-v3")
                await CustomPhraseTests.CheckVersion3HostAsync(endpoint, deadline.Token).ConfigureAwait(false);
            else if (args[0] == "--phrase-busy")
                await CustomPhraseTests.CheckBusyHostAsync(endpoint, profile, deadline.Token).ConfigureAwait(false);
            else if (args[0] == "--quick-phrases-v4")
                await QuickPhraseTests.CheckVersion4HostAsync(endpoint, deadline.Token).ConfigureAwait(false);
            else if (args[0] == "--quick-phrases")
                await QuickPhraseTests.RunAsync(endpoint, profile, deadline.Token).ConfigureAwait(false);
            else
                await CustomPhraseTests.RunAsync(endpoint, profile, deadline.Token).ConfigureAwait(false);
            return Harness.Report();
        }

        if (args is ["--with-scel" or "--scel-only", var package, var lookup])
        {
            if (!TryIsolatedEndpoint(out var isolated) ||
                Environment.GetEnvironmentVariable("FUSION_SETTINGS_GLOBAL_PROFILE") is not { Length: > 0 } homeRoot)
                return 2;
            await ScelTests.RunAsync(isolated, homeRoot, package, lookup).ConfigureAwait(false);
            if (args[0] == "--scel-only")
                return Harness.Report();
        }

        if (args is ["--dictionary-only"])
        {
            if (!TryIsolatedEndpoint(out _) ||
                string.IsNullOrWhiteSpace(Environment.GetEnvironmentVariable("FUSION_SETTINGS_GLOBAL_PROFILE")))
            {
                Console.Error.WriteLine("Set the isolated dictionary Host endpoint and profile.");
                return 2;
            }
            await DictionarySectionAsync().ConfigureAwait(false);
            return Harness.Report();
        }

        // A post-restart check is a different run on purpose: the Host has been stopped and
        // started again against the same profile, and all this run does is read what the
        // previous one wrote. Nothing is edited, so nothing is overwritten.
        var expectation = Environment.GetEnvironmentVariable("FUSION_SETTINGS_GLOBAL_EXPECT");
        var presentationExpectation =
            Environment.GetEnvironmentVariable("FUSION_SETTINGS_PRESENTATION_EXPECT");
        var punctuationExpectation =
            Environment.GetEnvironmentVariable("FUSION_SETTINGS_PUNCTUATION_EXPECT");
        if (!string.IsNullOrWhiteSpace(expectation) || !string.IsNullOrWhiteSpace(presentationExpectation) ||
            !string.IsNullOrWhiteSpace(punctuationExpectation))
        {
            return await VerifyPersistedAsync(expectation, presentationExpectation,
                                              punctuationExpectation).ConfigureAwait(false);
        }

        if (args is ["--words", var wordsHome, var step])
        {
            if (!TryIsolatedEndpoint(out var wordsEndpoint))
                return 2;
            await BackupTests.WordsAsync(wordsEndpoint, wordsHome, step).ConfigureAwait(false);
            return Harness.Report();
        }
        if (args is ["--live-backup", var home])
        {
            if (!TryIsolatedEndpoint(out var backupEndpoint))
                return 2;
            BackupTests.Packaged(backupEndpoint, home);
            return Harness.Report();
        }
        if (args is not ["--updates-only"])
        {
            BackupTests.Run();
            await BackupTests.WordClientAsync().ConfigureAwait(false);
            await BackupTests.LiveTestsAsync().ConfigureAwait(false);
        }
        if (args is ["--backup-only"])
            return Harness.Report();

        await UpdateCheckTests.RunAsync().ConfigureAwait(false);
        if (args is ["--updates-only"])
            return Harness.Report();

        await DictionaryCatalogTests.RunAsync().ConfigureAwait(false);
        DictionaryRowStateTests.Run();
        WireTests.Run();
        ModelTests.Run();
        KeyTests.Run();
        WindowsKeyDeliveryTests.Run();
        ShortcutPresetTests.Run();
        ImListAndEndpointTests.Run();

        // The Chinese presentation of the mixed-input options: labels, groups and one label
        // per stored value. This reads the same table file the window compiles, so it needs
        // no Host.
        MixedOptionTests.RunTableChecks();
        OptionInventoryTests.Run();
        PunctuationMapTests.Run();

        // The two ends of the wire carry the protocol version as separate literals; nothing
        // else compares them, and a mismatch fails the handshake rather than degrading.
        ProtocolVersionTests.Run();
        CustomPhraseTests.CheckCodec();

        // The controlled-peer checks use a real pipe in this process, so they need no Host.
        await ClientTests.RunAsync().ConfigureAwait(false);

        // An uncertain method-list write and a reconnect, driven through the workspace against
        // a scripted peer: both are sequences of replies, not single-response cases.
        await RecoveryTests.RunAsync().ConfigureAwait(false);

        // One save, and a Host that is busy because a buffer is live: the window waits and
        // resubmits, and only that answer is ever retried.
        await BusyWaitTests.RunAsync().ConfigureAwait(false);
        await BusyWaitTests.PlacementsShareOneWriteAsync().ConfigureAwait(false);

        // The workspace path needs a real Host; it skips without one.
        await WorkspaceTests.RunAsync().ConfigureAwait(false);

        // The global save needs a real Host with a writable profile; it skips without one.
        await GlobalSaveSectionAsync().ConfigureAwait(false);

        // The candidate-presentation save needs the same writable profile, for the same reason.
        await PresentationSaveSectionAsync().ConfigureAwait(false);

        // The zh_CN punctuation map, including a file-backed save failure and an invalid row.
        await PunctuationSaveSectionAsync().ConfigureAwait(false);

        // And the stored values behind 辅助筛选 and 混输空格, on the same profile.
        await MixedOptionSectionAsync().ConfigureAwait(false);

        // Dictionary management: list, import, conflict, corrupt file, enable, delete.
        await DictionarySectionAsync().ConfigureAwait(false);

        // And what the save bar says when one page is stored and another is refused.
        await PartialSaveSectionAsync().ConfigureAwait(false);
        if (TryIsolatedEndpoint(out var phraseEndpoint) &&
            Environment.GetEnvironmentVariable("FUSION_SETTINGS_GLOBAL_PROFILE") is { Length: > 0 } phraseProfile)
        {
            using var cancellation = new CancellationTokenSource(TimeSpan.FromSeconds(120));
            await CustomPhraseTests.RunAsync(phraseEndpoint, phraseProfile, cancellation.Token).ConfigureAwait(false);
        }

        // The quick phrase editor: set list, draft rules, the skipped-line confirmation, the
        // conflict path, a locked file, restore backups and enable/disable.
        if (TryIsolatedEndpoint(out var quickPhraseEndpoint) &&
            Environment.GetEnvironmentVariable("FUSION_SETTINGS_GLOBAL_PROFILE") is { Length: > 0 } quickPhraseProfile)
        {
            using var cancellation = new CancellationTokenSource(TimeSpan.FromSeconds(120));
            await QuickPhraseTests.RunAsync(quickPhraseEndpoint, quickPhraseProfile, cancellation.Token)
                .ConfigureAwait(false);
        }

        // The real-Host checks run only when an isolated endpoint is supplied; they never
        // fall back to the installed product's pipe.
        var includeIntegration = args.Length == 0 || Array.IndexOf(args, "--no-integration") < 0;
        if (includeIntegration)
        {
            await IntegrationTests.RunAsync().ConfigureAwait(false);
        }
        else
        {
            Console.WriteLine("-- integration: SKIPPED (--no-integration)");
        }

        return Harness.Report();
    }

    private static async Task GlobalSaveSectionAsync()
    {
        var profile = Environment.GetEnvironmentVariable("FUSION_SETTINGS_GLOBAL_PROFILE");
        if (string.IsNullOrWhiteSpace(profile))
        {
            Harness.Section("global: SKIPPED (FUSION_SETTINGS_GLOBAL_PROFILE is not set)");
            return;
        }

        if (!TryIsolatedEndpoint(out var endpoint))
        {
            return;
        }

        using var cancellation = new CancellationTokenSource(TimeSpan.FromSeconds(120));
        await GlobalSaveTests.RunAsync(endpoint, profile, cancellation.Token).ConfigureAwait(false);
    }

    private static async Task PresentationSaveSectionAsync()
    {
        var profile = Environment.GetEnvironmentVariable("FUSION_SETTINGS_GLOBAL_PROFILE");
        if (string.IsNullOrWhiteSpace(profile))
        {
            Harness.Section("candidate layout: SKIPPED (FUSION_SETTINGS_GLOBAL_PROFILE is not set)");
            return;
        }

        if (!TryIsolatedEndpoint(out var endpoint))
        {
            return;
        }

        using var cancellation = new CancellationTokenSource(TimeSpan.FromSeconds(120));
        await PresentationSaveTests.RunAsync(endpoint, profile, cancellation.Token).ConfigureAwait(false);
    }

    private static async Task PunctuationSaveSectionAsync()
    {
        var profile = Environment.GetEnvironmentVariable("FUSION_SETTINGS_GLOBAL_PROFILE");
        if (string.IsNullOrWhiteSpace(profile))
        {
            Harness.Section("punctuation: SKIPPED (FUSION_SETTINGS_GLOBAL_PROFILE is not set)");
            return;
        }

        if (!TryIsolatedEndpoint(out var endpoint))
        {
            return;
        }

        using var cancellation = new CancellationTokenSource(TimeSpan.FromSeconds(120));
        await PunctuationSaveTests.RunAsync(endpoint, profile, cancellation.Token).ConfigureAwait(false);
    }

    private static async Task MixedOptionSectionAsync()
    {
        var profile = Environment.GetEnvironmentVariable("FUSION_SETTINGS_GLOBAL_PROFILE");
        if (string.IsNullOrWhiteSpace(profile))
        {
            Harness.Section("mixed options: SKIPPED (FUSION_SETTINGS_GLOBAL_PROFILE is not set)");
            return;
        }

        if (!TryIsolatedEndpoint(out var endpoint))
        {
            return;
        }

        using var cancellation = new CancellationTokenSource(TimeSpan.FromSeconds(120));
        await MixedOptionTests.RunAgainstHostAsync(endpoint, cancellation.Token).ConfigureAwait(false);
    }

    private static async Task DictionarySectionAsync()
    {
        var profile = Environment.GetEnvironmentVariable("FUSION_SETTINGS_GLOBAL_PROFILE");
        if (string.IsNullOrWhiteSpace(profile))
        {
            Harness.Section("dictionaries: SKIPPED (FUSION_SETTINGS_GLOBAL_PROFILE is not set)");
            return;
        }

        if (!TryIsolatedEndpoint(out var endpoint))
        {
            return;
        }

        using var cancellation = new CancellationTokenSource(TimeSpan.FromSeconds(120));
        await DictionaryTests.RunAsync(endpoint, profile, cancellation.Token).ConfigureAwait(false);
        await DictionaryReplacementTests.RunAsync(endpoint, profile, cancellation.Token).ConfigureAwait(false);
    }

    private static async Task PartialSaveSectionAsync()
    {
        var profile = Environment.GetEnvironmentVariable("FUSION_SETTINGS_GLOBAL_PROFILE");
        if (string.IsNullOrWhiteSpace(profile))
        {
            Harness.Section("partial save: SKIPPED (FUSION_SETTINGS_GLOBAL_PROFILE is not set)");
            return;
        }

        if (!TryIsolatedEndpoint(out var endpoint))
        {
            return;
        }

        using var cancellation = new CancellationTokenSource(TimeSpan.FromSeconds(120));
        await PartialSaveTests.RunAsync(endpoint, profile, cancellation.Token).ConfigureAwait(false);
    }

    private static async Task<int> VerifyPersistedAsync(string? expectation,
                                                       string? presentationExpectation,
                                                       string? punctuationExpectation)
    {
        if (!TryIsolatedEndpoint(out var endpoint))
        {
            return Harness.Report();
        }

        using var cancellation = new CancellationTokenSource(TimeSpan.FromSeconds(60));
        if (!string.IsNullOrWhiteSpace(expectation))
        {
            await GlobalSaveTests.VerifyPersistedAsync(endpoint, expectation, cancellation.Token)
                .ConfigureAwait(false);
        }

        if (!string.IsNullOrWhiteSpace(presentationExpectation))
        {
            await PresentationSaveTests.VerifyPersistedAsync(endpoint, presentationExpectation,
                cancellation.Token).ConfigureAwait(false);
        }

        if (!string.IsNullOrWhiteSpace(punctuationExpectation))
        {
            await PunctuationSaveTests.VerifyPersistedAsync(endpoint, punctuationExpectation,
                cancellation.Token).ConfigureAwait(false);
        }

        return Harness.Report();
    }

    private static bool TryIsolatedEndpoint(out string endpoint)
    {
        endpoint = string.Empty;
        var configured = Environment.GetEnvironmentVariable("FUSION_SETTINGS_TEST_PIPE");
        if (string.IsNullOrWhiteSpace(configured))
        {
            Harness.Section("global: SKIPPED (FUSION_SETTINGS_TEST_PIPE is not set)");
            return false;
        }

        var normalized = PipeEndpoint.Normalize(configured);
        if (normalized is null || PipeEndpoint.IsProduction(normalized))
        {
            throw new InvalidOperationException(
                "FUSION_SETTINGS_TEST_PIPE must name an isolated endpoint, not the production one");
        }

        endpoint = normalized;
        return true;
    }
}
