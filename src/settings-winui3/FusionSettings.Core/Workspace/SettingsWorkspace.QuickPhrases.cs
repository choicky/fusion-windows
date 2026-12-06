using System.Collections.Generic;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Fusion.Settings.Model;
using Fusion.Settings.Presentation;

namespace Fusion.Settings.Workspace;

public sealed partial class SettingsWorkspace
{
    private const string QuickPhraseSavePage = PresentationMap.PhraseQuick;
    private string _quickPhraseNotice = string.Empty;

    public QuickPhraseSetList? QuickPhraseSets { get; private set; }
    public string? SelectedQuickPhraseSetName { get; private set; }
    public QuickPhraseDraft? QuickPhrases { get; private set; }

    /// <summary>True once the page has read the set list; the page loads lazily.</summary>
    public bool QuickPhrasesLoaded => QuickPhraseSets is not null;

    public QuickPhraseSet? SelectedQuickPhraseSet =>
        QuickPhraseSets?.Sets.FirstOrDefault(set => set.Name == SelectedQuickPhraseSetName);

    public string QuickPhraseNotice
    {
        get => _quickPhraseNotice;
        private set => Set(ref _quickPhraseNotice, value);
    }

    public bool AddQuickPhrase(QuickPhraseEntry entry)
    {
        if (IsBusy || QuickPhrases is not { } draft || !QuickPhraseEntryValid(entry, allowEmptyPhrase: false))
            return false;
        draft.Add(entry);
        OnQuickPhraseEdit(draft);
        return true;
    }

    public bool SetQuickPhrase(int index, QuickPhraseEntry entry)
    {
        if (IsBusy || QuickPhrases is not { } draft || (uint)index >= draft.Edits.Count)
            return false;

        // An empty record read from the file may be edited or deleted, but never created:
        // clearing a phrase that had content is the same thing as adding an empty one.
        bool allowEmptyPhrase = draft.Edits[index].Value.Phrase.Length == 0;
        if (!QuickPhraseEntryValid(entry, allowEmptyPhrase))
            return false;
        draft.Set(index, entry);
        OnQuickPhraseEdit(draft);
        return true;
    }

    public bool RemoveQuickPhrase(int index)
    {
        if (IsBusy || QuickPhrases is not { } draft || (uint)index >= draft.Edits.Count)
            return false;
        draft.Remove(index);
        OnQuickPhraseEdit(draft);
        return true;
    }

    private static bool QuickPhraseEntryValid(QuickPhraseEntry entry, bool allowEmptyPhrase) =>
        entry.Keyword.Length > 0 && (allowEmptyPhrase || entry.Phrase.Length > 0);

    private void OnQuickPhraseEdit(QuickPhraseDraft draft)
    {
        if (!draft.RequiresReload)
            QuickPhraseNotice = string.Empty;
        Raise(nameof(HasChanges));
    }

    private void DiscardQuickPhraseEdits()
    {
        if (QuickPhrases is not { } draft)
            return;
        draft.Revert();
        QuickPhraseNotice = draft.RequiresReload ? PresentationMap.QuickPhraseNeedsReload : string.Empty;
    }

    /// <summary>The page's first read and its reload; both keep the selection when it still exists.</summary>
    public async Task<bool> ReloadQuickPhrasesAsync(bool discardEdits = false,
                                                     CancellationToken cancellationToken = default)
    {
        if ((!discardEdits && QuickPhrases?.HasChanges == true) || !TryBeginOperation())
            return false;

        try
        {
            return await ReadQuickPhraseSetsAsync(cancellationToken).ConfigureAwait(true);
        }
        finally
        {
            EndOperation();
        }
    }

    /// <summary>Switches the open set, refusing while another set has unsaved edits unless told to discard.</summary>
    public async Task<bool> OpenQuickPhraseSetAsync(string name, bool discardEdits = false,
                                                     CancellationToken cancellationToken = default)
    {
        if (IsBusy)
            return false;
        if (QuickPhrasesLoaded && !QuickPhraseSets!.Sets.Any(set => set.Name == name))
            return false;
        if (name == SelectedQuickPhraseSetName && QuickPhrases is not null)
            return true;
        if (!discardEdits && QuickPhrases?.HasChanges == true)
            return false;
        if (!TryBeginOperation())
            return false;

        try
        {
            // The selection follows the draft, never the other way round: a failed read
            // leaves the open set and its draft untouched instead of pairing them with
            // the new name.
            var result = await _client.ReadQuickPhraseSetAsync(name, cancellationToken)
                .ConfigureAwait(true);
            if (!result.IsOk)
            {
                NoteIfConnectionLost(result);
                QuickPhraseNotice = PresentationMap.QuickPhraseLoadFailed(
                    Describe(result.Status, result.Error));
                return false;
            }

            MarkConnected();
            SelectedQuickPhraseSetName = name;
            QuickPhraseNotice = string.Empty;
            AdoptQuickPhrases(result.Value!);
            Raise(nameof(SelectedQuickPhraseSetName));
            Raise(nameof(SelectedQuickPhraseSet));
            return true;
        }
        finally
        {
            EndOperation();
        }
    }

    /// <summary>
    /// Restores the open set to the installed content. The App asks the user first; the Host
    /// backs the user copy up before removing it and is the one that decides whether one exists.
    /// </summary>
    public async Task<bool> RestoreQuickPhraseSetAsync(CancellationToken cancellationToken = default)
    {
        if (IsBusy || SelectedQuickPhraseSetName is not { } name || QuickPhrases is null ||
            !TryBeginOperation())
            return false;

        try
        {
            bool hadCopy = SelectedQuickPhraseSet?.UserCopy == true;
            var result = await _client.RestoreQuickPhraseSetAsync(name, cancellationToken)
                .ConfigureAwait(true);
            switch (result.Status)
            {
                case SettingsStatus.Ok:
                    MarkConnected();
                    return await RefreshQuickPhrasesAfterActionAsync(
                        hadCopy ? PresentationMap.QuickPhraseRestored
                                : PresentationMap.QuickPhraseAlreadyDefault,
                        cancellationToken).ConfigureAwait(true);

                case SettingsStatus.Indeterminate:
                    NoteIfConnectionLost(result);
                    return await RefreshQuickPhrasesAfterActionAsync(
                        PresentationMap.QuickPhraseUncertain, cancellationToken).ConfigureAwait(true);

                default:
                    NoteIfConnectionLost(result);
                    QuickPhraseNotice = PresentationMap.QuickPhraseActionFailed(
                        Describe(result.Status, result.Error));
                    return false;
            }
        }
        finally
        {
            EndOperation();
        }
    }

    /// <summary>Writes or removes the user's <c>.mb.disable</c> marker through the Host.</summary>
    public async Task<bool> SetQuickPhraseSetEnabledAsync(string name, bool enabled,
                                                          CancellationToken cancellationToken = default)
    {
        if (IsBusy || !TryBeginOperation())
            return false;

        try
        {
            var result = await _client.SetQuickPhraseSetEnabledAsync(name, enabled, cancellationToken)
                .ConfigureAwait(true);
            switch (result.Status)
            {
                case SettingsStatus.Ok:
                    MarkConnected();
                    AdoptQuickPhraseSets(result.Value!);
                    QuickPhraseNotice = enabled ? PresentationMap.QuickPhraseEnabled(name)
                                                : PresentationMap.QuickPhraseDisabled(name);
                    return true;

                case SettingsStatus.Indeterminate:
                    NoteIfConnectionLost(result);
                    // Only the list is reconciled here: the toggle may have landed, but the
                    // open draft and its unsaved edits must survive as they do on success.
                    var reread = await ReadQuickPhraseSetListOnlyAsync(cancellationToken)
                        .ConfigureAwait(true);
                    if (reread)
                        QuickPhraseNotice = PresentationMap.QuickPhraseToggleUncertain(name);
                    return reread;

                default:
                    NoteIfConnectionLost(result);
                    QuickPhraseNotice = PresentationMap.QuickPhraseActionFailed(
                        Describe(result.Status, result.Error));
                    return false;
            }
        }
        finally
        {
            EndOperation();
        }
    }

    private async Task<bool> ReadQuickPhraseSetsAsync(CancellationToken cancellationToken)
    {
        var result = await _client.ListQuickPhraseSetsAsync(cancellationToken).ConfigureAwait(true);
        if (!result.IsOk)
        {
            NoteIfConnectionLost(result);
            QuickPhraseNotice = PresentationMap.QuickPhraseLoadFailed(Describe(result.Status, result.Error));
            return false;
        }

        MarkConnected();
        AdoptQuickPhraseSets(result.Value!);
        return SelectedQuickPhraseSetName is { } name
            ? await ReadQuickPhraseDraftAsync(name, cancellationToken).ConfigureAwait(true)
            : true;
    }

    /// <summary>Re-reads only the set list; the open draft and its unsaved edits stay.</summary>
    private async Task<bool> ReadQuickPhraseSetListOnlyAsync(CancellationToken cancellationToken)
    {
        var result = await _client.ListQuickPhraseSetsAsync(cancellationToken).ConfigureAwait(true);
        if (!result.IsOk)
        {
            NoteIfConnectionLost(result);
            QuickPhraseNotice = PresentationMap.QuickPhraseLoadFailed(Describe(result.Status, result.Error));
            return false;
        }

        MarkConnected();
        AdoptQuickPhraseSets(result.Value!);
        return true;
    }

    private async Task<bool> ReadQuickPhraseDraftAsync(string name, CancellationToken cancellationToken)
    {
        var result = await _client.ReadQuickPhraseSetAsync(name, cancellationToken).ConfigureAwait(true);
        if (result.IsOk)
        {
            MarkConnected();
            AdoptQuickPhrases(result.Value!);
            QuickPhraseNotice = string.Empty;
            return true;
        }

        NoteIfConnectionLost(result);
        QuickPhraseNotice = PresentationMap.QuickPhraseLoadFailed(Describe(result.Status, result.Error));
        return false;
    }

    /// <summary>
    /// Re-reads the list, then the selected draft, after an action that changed the Host's
    /// files. The action's own sentence replaces the read's silence once both succeed.
    /// </summary>
    private async Task<bool> RefreshQuickPhrasesAfterActionAsync(string notice,
                                                                 CancellationToken cancellationToken)
    {
        bool reread = await ReadQuickPhraseSetsAsync(cancellationToken).ConfigureAwait(true);
        if (reread)
            QuickPhraseNotice = notice;
        return reread;
    }

    private async Task<SaveOutcome> SaveQuickPhraseDraftAsync(QuickPhraseDraft draft,
                                                              bool confirmSkippedLines,
                                                              CancellationToken cancellationToken)
    {
        if (draft.RequiresReload)
            return QuickPhraseOutcome(PresentationMap.QuickPhraseConflict);
        if (draft.SkippedLines > 0 && !confirmSkippedLines)
            return QuickPhraseOutcome(PresentationMap.QuickPhraseSkippedWarning(draft.SkippedLines));
        if (SelectedQuickPhraseSetName is not { } name)
            return QuickPhraseOutcome(PresentationMap.QuickPhraseNoSet);

        var entries = draft.EntriesForSave();
        var result = await _client.SaveQuickPhraseSetAsync(name, draft.Revision, entries, cancellationToken)
            .ConfigureAwait(true);
        switch (result.Status)
        {
            case SettingsStatus.Ok:
                MarkConnected();
                AdoptQuickPhrases(result.Value!);
                UpdateQuickPhraseSet(name, result.Value!);
                return QuickPhraseOutcome(PresentationMap.QuickPhraseSaved);

            case SettingsStatus.Busy:
                bool stopped = NoteBusyIncarnation(result.HostIncarnation);
                QuickPhraseNotice = Describe(result.Status, result.Error);
                return new SaveOutcome(PresentationMap.QuickPhraseSaveResult(WaitingText(result.Error)),
                    !stopped);

            case SettingsStatus.Conflict:
                draft.RequiresReload = true;
                return QuickPhraseOutcome(PresentationMap.QuickPhraseConflict);

            case SettingsStatus.Indeterminate:
                var reread = await _client.ReadQuickPhraseSetAsync(name, cancellationToken)
                    .ConfigureAwait(true);
                if (reread.IsOk && reread.Value is { } current)
                {
                    MarkConnected();
                    if (!current.Noncanonical && QuickPhraseDraft.SameEntries(current.Entries, entries))
                    {
                        AdoptQuickPhrases(current);
                        UpdateQuickPhraseSet(name, current);
                        return QuickPhraseOutcome(PresentationMap.QuickPhraseConfirmedByReload);
                    }
                    if (current.Revision == draft.Revision)
                        return QuickPhraseOutcome(PresentationMap.QuickPhraseUnchangedByReload);
                }
                NoteIfConnectionLost(reread);
                draft.RequiresReload = true;
                return QuickPhraseOutcome(PresentationMap.QuickPhraseUncertain);

            default:
                NoteIfConnectionLost(result);
                return QuickPhraseOutcome(
                    PresentationMap.QuickPhraseSaveFailed(Describe(result.Status, result.Error)));
        }
    }

    private void AdoptQuickPhraseSets(QuickPhraseSetList sets)
    {
        QuickPhraseSets = sets;
        var keep = SelectedQuickPhraseSetName;
        if (keep is null || !sets.Sets.Any(set => set.Name == keep))
            SelectedQuickPhraseSetName = sets.Sets.Count > 0 ? sets.Sets[0].Name : null;
        if (SelectedQuickPhraseSetName is null && QuickPhrases is not null)
        {
            QuickPhrases = null;
            Raise(nameof(QuickPhrases));
        }
        Raise(nameof(QuickPhraseSets));
        Raise(nameof(QuickPhrasesLoaded));
        Raise(nameof(SelectedQuickPhraseSetName));
        Raise(nameof(SelectedQuickPhraseSet));
    }

    private void UpdateQuickPhraseSet(string name, QuickPhraseSnapshot snapshot)
    {
        if (QuickPhraseSets is not { } sets)
            return;
        int index = -1;
        for (int i = 0; i < sets.Sets.Count; ++i)
        {
            if (sets.Sets[i].Name == name)
            {
                index = i;
                break;
            }
        }
        if (index < 0)
            return;

        // The save can create the user copy of an installed set, and it changes the count.
        var updated = new List<QuickPhraseSet>(sets.Sets)
        {
            [index] = sets.Sets[index] with
            {
                UserCopy = snapshot.UserCopy,
                Entries = snapshot.Entries.Count,
            },
        };
        QuickPhraseSets = new QuickPhraseSetList(updated);
        Raise(nameof(QuickPhraseSets));
        Raise(nameof(SelectedQuickPhraseSet));
    }

    private void AdoptQuickPhrases(QuickPhraseSnapshot snapshot)
    {
        QuickPhrases = new QuickPhraseDraft(snapshot);
        Raise(nameof(QuickPhrases));
        Raise(nameof(HasChanges));
    }

    private SaveOutcome QuickPhraseOutcome(string text)
    {
        QuickPhraseNotice = text;
        return new SaveOutcome(PresentationMap.QuickPhraseSaveResult(text), false);
    }

    /// <summary>
    /// The reload path's part: a clean draft is re-read, a dirty one survives a reconnect with
    /// only the list refreshed around it, so a save against a moved file answers Conflict.
    /// </summary>
    private async Task RefreshQuickPhrasesAfterReloadAsync(bool preserveEdits,
                                                           CancellationToken cancellationToken)
    {
        if (QuickPhraseSets is null)
            return;
        if (preserveEdits && QuickPhrases?.HasChanges == true)
        {
            var list = await _client.ListQuickPhraseSetsAsync(cancellationToken).ConfigureAwait(true);
            if (list.IsOk)
            {
                QuickPhraseSets = list.Value!;
                Raise(nameof(QuickPhraseSets));
                Raise(nameof(SelectedQuickPhraseSet));
            }
            return;
        }
        await ReadQuickPhraseSetsAsync(cancellationToken).ConfigureAwait(true);
    }
}
