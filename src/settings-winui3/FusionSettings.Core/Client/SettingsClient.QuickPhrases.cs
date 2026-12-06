using System;
using System.Collections.Generic;
using System.Threading;
using System.Threading.Tasks;
using Fusion.Settings.Ipc;
using Fusion.Settings.Model;

namespace Fusion.Settings.Client;

public sealed partial class SettingsClient
{
    public Task<SettingsResult<QuickPhraseSetList>> ListQuickPhraseSetsAsync(
        CancellationToken cancellationToken = default) =>
        RunAsync<QuickPhraseSetList>(MessageType.SettingsListQuickPhraseSetsRequest,
            Array.Empty<byte>(), MessageType.SettingsListQuickPhraseSetsResponse,
            QuickPhraseCodec.TryDecodeSetList, isMutation: false, cancellationToken,
            allowConflict: true);

    public Task<SettingsResult<QuickPhraseSnapshot>> ReadQuickPhraseSetAsync(
        string name, CancellationToken cancellationToken = default)
    {
        byte[] payload;
        try
        {
            payload = QuickPhraseCodec.EncodeName(name);
        }
        catch (ArgumentException exception)
        {
            return Task.FromResult(SettingsResult.Failure<QuickPhraseSnapshot>(
                SettingsStatus.Invalid, exception.Message, 0));
        }

        return RunAsync<QuickPhraseSnapshot>(MessageType.SettingsReadQuickPhraseSetRequest, payload,
            MessageType.SettingsReadQuickPhraseSetResponse, QuickPhraseCodec.TryDecodeSnapshot,
            isMutation: false, cancellationToken, replyLimit: WireLimits.MaxQuickPhrasePayload,
            allowConflict: true);
    }

    public Task<SettingsResult<QuickPhraseSnapshot>> SaveQuickPhraseSetAsync(string name,
        string revision, IReadOnlyList<QuickPhraseEntry> entries, CancellationToken cancellationToken = default)
    {
        byte[] payload;
        try
        {
            payload = QuickPhraseCodec.EncodeSave(name, revision, entries);
        }
        catch (ArgumentException exception)
        {
            return Task.FromResult(SettingsResult.Failure<QuickPhraseSnapshot>(
                SettingsStatus.Invalid, exception.Message, 0));
        }

        return RunAsync<QuickPhraseSnapshot>(MessageType.SettingsSaveQuickPhraseSetRequest, payload,
            MessageType.SettingsSaveQuickPhraseSetResponse, QuickPhraseCodec.TryDecodeSnapshot,
            isMutation: true, cancellationToken, replyLimit: WireLimits.MaxQuickPhrasePayload,
            allowConflict: true);
    }

    public Task<SettingsResult<QuickPhraseSnapshot>> RestoreQuickPhraseSetAsync(
        string name, CancellationToken cancellationToken = default)
    {
        byte[] payload;
        try
        {
            payload = QuickPhraseCodec.EncodeName(name);
        }
        catch (ArgumentException exception)
        {
            return Task.FromResult(SettingsResult.Failure<QuickPhraseSnapshot>(
                SettingsStatus.Invalid, exception.Message, 0));
        }

        return RunAsync<QuickPhraseSnapshot>(MessageType.SettingsRestoreQuickPhraseSetRequest, payload,
            MessageType.SettingsRestoreQuickPhraseSetResponse, QuickPhraseCodec.TryDecodeSnapshot,
            isMutation: true, cancellationToken, replyLimit: WireLimits.MaxQuickPhrasePayload,
            allowConflict: true);
    }

    public Task<SettingsResult<QuickPhraseSetList>> SetQuickPhraseSetEnabledAsync(string name,
        bool enabled, CancellationToken cancellationToken = default)
    {
        byte[] payload;
        try
        {
            payload = QuickPhraseCodec.EncodeSetEnabled(name, enabled);
        }
        catch (ArgumentException exception)
        {
            return Task.FromResult(SettingsResult.Failure<QuickPhraseSetList>(
                SettingsStatus.Invalid, exception.Message, 0));
        }

        return RunAsync<QuickPhraseSetList>(MessageType.SettingsSetQuickPhraseSetEnabledRequest,
            payload, MessageType.SettingsSetQuickPhraseSetEnabledResponse,
            QuickPhraseCodec.TryDecodeSetList, isMutation: true, cancellationToken,
            allowConflict: true);
    }
}
