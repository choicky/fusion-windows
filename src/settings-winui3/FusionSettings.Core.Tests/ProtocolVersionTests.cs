using System;
using System.IO;
using System.Text.RegularExpressions;
using Fusion.Settings.Ipc;

namespace Fusion.Settings.Tests;

/// <summary>
/// The C++ and C# ends of the wire protocol must agree on the version number.
/// </summary>
/// <remarks>
/// <para>
/// The two ends carry it as separate literals — <c>fusion::ipc::protocol_version</c> in
/// <c>include/fusion/ipc_protocol.hpp</c> and <see cref="WireLimits.ProtocolVersion"/> here —
/// and both check it exactly, so a mismatch is not a warning: the handshake fails and the
/// client is served nothing.
/// </para>
/// <para>
/// That is what happened when the protocol went 4 → 5 for the candidate font: the C++ side
/// moved, the C# constant did not, and every check still passed because none of them compared
/// the two. This check exists so the next shape change cannot pass without both sides moving.
/// It reads the header from the repository rather than trusting a copy, and it fails — not
/// skips — when the header cannot be found, because a guard that quietly does nothing is the
/// failure it is meant to prevent.
/// </para>
/// </remarks>
internal static class ProtocolVersionTests
{
    public static void Run()
    {
        Harness.Section("protocol: the C++ and C# versions are the same literal");

        var header = FindSource("include", "fusion", "ipc_protocol.hpp");
        Harness.Check(header is not null,
            "include/fusion/ipc_protocol.hpp is reachable from the test binary");
        if (header is null)
        {
            Console.WriteLine("   searched upwards from " + AppContext.BaseDirectory);
            return;
        }

        var text = File.ReadAllText(header);
        var match = Regex.Match(text, @"protocol_version\s*=\s*(\d+)\s*;");
        Harness.Check(match.Success, "the header declares protocol_version as a literal");
        if (!match.Success)
        {
            return;
        }

        var cpp = uint.Parse(match.Groups[1].Value);
        Console.WriteLine($"   C++ {cpp} ({header}) vs C# {WireLimits.ProtocolVersion}");
        Harness.CheckEqual(WireLimits.ProtocolVersion, cpp,
            "WireLimits.ProtocolVersion matches fusion::ipc::protocol_version");
        Harness.CheckEqual(14u, cpp, "transport protocol literal is 14 at both ends");
        Harness.CheckEqual(7u, WireLimits.SettingsApiVersion, "settings API version is 7");

        var settingsHeader = FindSource("include", "fusion", "settings_protocol.hpp");
        Harness.Check(settingsHeader is not null, "the C++ settings protocol header is reachable");
        if (settingsHeader is null)
            return;

        var snapshot = File.ReadAllText(FindSource("src", "fcitx", "learned_snapshot.hpp")!);
        Harness.Check(snapshot.Contains($"folder[] = L\"{Backup.LiveBackup.Backups}/{Backup.LiveBackup.Snapshot}\";"),
            "Host and Settings use the same private snapshot folder");
        foreach (string name in Backup.PersonalFiles.Learned)
            Harness.Check(snapshot.Contains($"[] = L\"{Path.GetFileName(name)}\";"), "snapshot leaf " + name);
        var settings = File.ReadAllText(settingsHeader);
        CheckLiteral(settings, "settings_api_version", WireLimits.SettingsApiVersion);
        CheckLiteral(settings, "settings_api_min_version", WireLimits.SettingsApiMinVersion);
        CheckLiteral(settings, "max_custom_phrase_rows", WireLimits.MaxCustomPhraseRows);
        CheckLiteral(settings, "custom_phrase_revision_length", WireLimits.CustomPhraseRevisionLength);
        // settings_api_version 5: QuickPhrase set management. The bounds come from the
        // largest shipped set, and the revision length is the same SHA-256 token shape.
        Harness.CheckEqual(5u, WireLimits.QuickPhraseApiVersion, "QuickPhrase requires API 5");
        CheckLiteral(settings, "settings_quick_phrase_api_version", WireLimits.QuickPhraseApiVersion);
        CheckLiteral(settings, "max_quickphrase_entries", WireLimits.MaxQuickPhraseEntries);
        CheckLiteral(settings, "max_quickphrase_payload", WireLimits.MaxQuickPhrasePayload);
        CheckLiteral(settings, "quickphrase_revision_length", WireLimits.QuickPhraseRevisionLength);
        // The transport ceiling a QuickPhrase reply must fit inside; both ends check it.
        CheckLiteral(text, "max_message_payload", WireLimits.MaxMessagePayload);
        // The wider, type-specific ceiling the two whole-set QuickPhrase messages use;
        // both ends must agree on it or one side rejects the other's large set frames.
        CheckLiteral(text, "max_quick_phrase_frame_payload", WireLimits.MaxQuickPhraseFramePayload);
        foreach (var type in new[] { MessageType.SettingsReadCustomPhrasesRequest,
            MessageType.SettingsReadCustomPhrasesResponse, MessageType.SettingsSaveCustomPhrasesRequest,
            MessageType.SettingsSaveCustomPhrasesResponse })
        {
            CheckLiteral(text, type.ToString(), (uint)type);
        }

        foreach (var type in new[] { MessageType.SettingsListQuickPhraseSetsRequest,
            MessageType.SettingsListQuickPhraseSetsResponse, MessageType.SettingsReadQuickPhraseSetRequest,
            MessageType.SettingsReadQuickPhraseSetResponse, MessageType.SettingsSaveQuickPhraseSetRequest,
            MessageType.SettingsSaveQuickPhraseSetResponse, MessageType.SettingsRestoreQuickPhraseSetRequest,
            MessageType.SettingsRestoreQuickPhraseSetResponse,
            MessageType.SettingsSetQuickPhraseSetEnabledRequest,
            MessageType.SettingsSetQuickPhraseSetEnabledResponse, MessageType.EntryRequest,
            MessageType.EntryResponse, MessageType.SettingsSavePersonalDataRequest,
            MessageType.SettingsSavePersonalDataResponse, MessageType.SettingsSearchWordsRequest,
            MessageType.SettingsSearchWordsResponse, MessageType.SettingsEditWordRequest,
            MessageType.SettingsEditWordResponse })
        {
            CheckLiteral(text, type.ToString(), (uint)type);
        }

        Harness.Check(Regex.IsMatch(text, @"max_message_type\s*=\s*static_cast<std::uint8_t>\(MessageType::SettingsEditWordResponse\)"),
            "native frame ceiling includes the learned word response");
        Harness.Check((uint)WireLimits.MaxQuickPhraseFramePayload > (uint)WireLimits.MaxQuickPhrasePayload,
            "the quick phrase payload bound fits inside its type-specific frame bound");
        var modelHeader = FindSource("include", "fusion", "settings.hpp");
        Harness.Check(modelHeader is not null, "the C++ settings model header is reachable");
        if (modelHeader is not null)
            CheckLiteral(File.ReadAllText(modelHeader), "Conflict", (uint)Fusion.Settings.Model.SettingsStatus.Conflict);
    }

    private static void CheckLiteral(string text, string name, uint expected)
    {
        var match = Regex.Match(text, $@"\b{Regex.Escape(name)}\s*=\s*(0x[0-9a-fA-F]+|\d+)\s*[,;]");
        Harness.Check(match.Success, $"C++ declares {name}");
        if (match.Success)
        {
            var digits = match.Groups[1].Value;
            uint value = digits.StartsWith("0x", StringComparison.Ordinal)
                ? Convert.ToUInt32(digits[2..], 16) : Convert.ToUInt32(digits, 10);
            Harness.CheckEqual(expected, value, $"{name} matches the C# value");
        }
    }

    /// <summary>
    /// Walks up from the test binary to the repository root. The project sits at
    /// <c>src/settings-winui3/FusionSettings.Core.Tests</c>, so the root is a few levels above
    /// the build output; nothing is assumed about how deep.
    /// </summary>
    internal static string? FindSource(params string[] relative)
    {
        var directory = new DirectoryInfo(AppContext.BaseDirectory);
        for (var level = 0; level < 12 && directory is not null; level++)
        {
            var candidate = Path.Combine(directory.FullName, Path.Combine(relative));
            if (File.Exists(candidate))
            {
                return candidate;
            }

            directory = directory.Parent;
        }

        return null;
    }
}
