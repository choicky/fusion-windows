using System;
using System.Collections.Generic;
using System.Threading;
using System.Threading.Tasks;
using Fusion.Settings.Ipc;
using Fusion.Settings.Model;

namespace Fusion.Settings.Client;

public sealed partial class SettingsClient
{
    public Task<SettingsResult<CustomPhraseSnapshot>> ReadCustomPhrasesAsync(CancellationToken cancellationToken = default) =>
        RunAsync<CustomPhraseSnapshot>(MessageType.SettingsReadCustomPhrasesRequest, Array.Empty<byte>(),
            MessageType.SettingsReadCustomPhrasesResponse, CustomPhraseCodec.TryDecodeSnapshot,
            isMutation: false, cancellationToken, customPhrases: true);

    public Task<SettingsResult<CustomPhraseSnapshot>> SaveCustomPhrasesAsync(string revision,
        IReadOnlyList<CustomPhraseRow> rows, CancellationToken cancellationToken = default)
    {
        byte[] payload;
        try
        {
            payload = CustomPhraseCodec.EncodeSave(revision, rows);
        }
        catch (ArgumentException exception)
        {
            return Task.FromResult(SettingsResult.Failure<CustomPhraseSnapshot>(
                SettingsStatus.Invalid, exception.Message, 0));
        }

        return RunAsync<CustomPhraseSnapshot>(MessageType.SettingsSaveCustomPhrasesRequest, payload,
            MessageType.SettingsSaveCustomPhrasesResponse, CustomPhraseCodec.TryDecodeSnapshot,
            isMutation: true, cancellationToken, customPhrases: true);
    }
}
