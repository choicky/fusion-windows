using System.Threading;
using System.Threading.Tasks;
using Fusion.Settings.Model;
using Fusion.Settings.Presentation;

namespace Fusion.Settings.Workspace;

public sealed partial class SettingsWorkspace
{
    private const string CustomPhraseSavePage = PresentationMap.PhraseCustom;
    private string _customPhraseNotice = string.Empty;

    public CustomPhraseDraft? CustomPhrases { get; private set; }
    public string CustomPhraseNotice
    {
        get => _customPhraseNotice;
        private set => Set(ref _customPhraseNotice, value);
    }

    public bool AddCustomPhrase(CustomPhraseRow row)
    {
        if (IsBusy || CustomPhrases is not { } draft)
            return false;
        draft.Add(row);
        OnCustomPhraseEdit(draft);
        return true;
    }

    public bool SetCustomPhrase(int index, CustomPhraseRow row)
    {
        if (IsBusy || CustomPhrases is not { } draft || (uint)index >= draft.Edits.Count)
            return false;
        draft.Set(index, row);
        OnCustomPhraseEdit(draft);
        return true;
    }

    public bool RemoveCustomPhrase(int index)
    {
        if (IsBusy || CustomPhrases is not { } draft || (uint)index >= draft.Edits.Count)
            return false;
        draft.Remove(index);
        OnCustomPhraseEdit(draft);
        return true;
    }

    private void OnCustomPhraseEdit(CustomPhraseDraft draft)
    {
        if (!draft.RequiresReload)
            CustomPhraseNotice = string.Empty;
        Raise(nameof(HasChanges));
    }

    private void DiscardCustomPhraseEdits()
    {
        if (CustomPhrases is not { } draft)
            return;
        draft.Revert();
        CustomPhraseNotice = draft.RequiresReload ? PresentationMap.CustomPhraseNeedsReload : string.Empty;
    }

    public async Task<bool> ReloadCustomPhrasesAsync(bool discardEdits = false,
                                                       CancellationToken cancellationToken = default)
    {
        if ((!discardEdits && CustomPhrases?.HasChanges == true) || !TryBeginOperation())
            return false;

        try
        {
            return await ReadCustomPhraseDraftAsync(cancellationToken).ConfigureAwait(true);
        }
        finally
        {
            EndOperation();
        }
    }

    private async Task<bool> ReadCustomPhraseDraftAsync(CancellationToken cancellationToken)
    {
        var result = await _client.ReadCustomPhrasesAsync(cancellationToken).ConfigureAwait(true);
        if (result.IsOk)
        {
            AdoptCustomPhrases(result.Value!);
            CustomPhraseNotice = string.Empty;
            return true;
        }

        NoteIfConnectionLost(result);
        CustomPhraseNotice = PresentationMap.CustomPhraseLoadFailed(Describe(result.Status, result.Error));
        return false;
    }

    private async Task<SaveOutcome> SaveCustomPhraseDraftAsync(CustomPhraseDraft draft,
        bool confirmRewrite, CancellationToken cancellationToken)
    {
        if (draft.RequiresReload)
            return PhraseOutcome(PresentationMap.CustomPhraseConflict);
        if (draft.Noncanonical && !confirmRewrite)
            return PhraseOutcome(PresentationMap.CustomPhraseRewriteWarning);

        var rows = draft.RowsForSave();
        var result = await _client.SaveCustomPhrasesAsync(draft.Revision, rows, cancellationToken)
            .ConfigureAwait(true);
        switch (result.Status)
        {
            case SettingsStatus.Ok:
                AdoptCustomPhrases(result.Value!);
                MarkConnected();
                return PhraseOutcome(PresentationMap.CustomPhraseSaved);

            case SettingsStatus.Busy:
                bool stopped = NoteBusyIncarnation(result.HostIncarnation);
                CustomPhraseNotice = Describe(result.Status, result.Error);
                return new SaveOutcome(PresentationMap.CustomPhraseSaveResult(WaitingText(result.Error)), !stopped);

            case SettingsStatus.Conflict:
                draft.RequiresReload = true;
                return PhraseOutcome(PresentationMap.CustomPhraseConflict);

            case SettingsStatus.Indeterminate:
                var reread = await _client.ReadCustomPhrasesAsync(cancellationToken).ConfigureAwait(true);
                if (reread.IsOk && reread.Value is { } current)
                {
                    MarkConnected();
                    if (!current.Noncanonical && CustomPhraseDraft.SameRows(current.Rows, rows))
                    {
                        AdoptCustomPhrases(current);
                        return PhraseOutcome(PresentationMap.CustomPhraseConfirmedByReload);
                    }
                    if (current.Revision == draft.Revision)
                        return PhraseOutcome(PresentationMap.CustomPhraseUnchangedByReload);
                }
                NoteIfConnectionLost(reread);
                draft.RequiresReload = true;
                return PhraseOutcome(PresentationMap.CustomPhraseUncertain);

            default:
                NoteIfConnectionLost(result);
                return PhraseOutcome(PresentationMap.CustomPhraseSaveFailed(Describe(result.Status, result.Error)));
        }
    }

    private void AdoptCustomPhrases(CustomPhraseSnapshot snapshot)
    {
        CustomPhrases = new CustomPhraseDraft(snapshot);
        Raise(nameof(CustomPhrases));
        Raise(nameof(HasChanges));
    }

    private SaveOutcome PhraseOutcome(string text)
    {
        CustomPhraseNotice = text;
        return new SaveOutcome(PresentationMap.CustomPhraseSaveResult(text), false);
    }
}
