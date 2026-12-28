using System;
using System.Collections.Generic;
using System.Linq;
using Fusion.Settings.Model;

namespace Fusion.Settings.Dictionaries;

public enum DictionaryState
{
    NotInstalled, Downloading, Paused, InstalledDisabled, Enabled, UpdateAvailable, PendingInstall,
}

[Flags]
public enum DictionaryActions
{
    None = 0, Download = 1, Pause = 2, Resume = 4, Cancel = 8, Toggle = 16, Delete = 32, Update = 64,
    CheckUpdate = 128, RetryInstall = 256,
}

public enum DictionaryTransfer { Idle, Active, Paused, PendingInstall }

/// <summary>
/// Resolves a catalog row from the Host's installed entry and the client's transfer state.
/// An active, paused or pending transfer takes precedence over installation state. When idle, the
/// verified installed hash identifies updates when available; size covers older installations.
/// Offered determines layout. Actions is the subset usable with the current list and session.
/// </summary>
public readonly record struct DictionaryRowState(DictionaryState State, DictionaryActions Offered, DictionaryActions Actions)
{
    // Updates already have a row in the installed section.
    public static bool ShowInMore(DictionaryEntry? installed, DictionaryTransfer transfer) =>
        installed is null && transfer != DictionaryTransfer.Idle;

    public bool Offers(DictionaryActions action) => (Offered & action) == action;
    public bool Allows(DictionaryActions action) => (Actions & action) == action;

    public static DictionaryRowState Resolve(DictionaryCatalogEntry entry, DictionaryEntry? installed,
        string? installedHash, DictionaryTransfer transfer, bool connected, bool busy = false, bool installing = false)
    {
        DictionaryRowState Row(DictionaryState state, DictionaryActions offered)
        {
            // The current download owns the busy session. Other cached transfers must wait.
            var usable = state == DictionaryState.Downloading
                ? (installing ? DictionaryActions.None : offered)
                : busy ? DictionaryActions.None
                : connected ? offered : offered & DictionaryActions.Cancel;
            return new(state, offered, usable);
        }

        if (transfer == DictionaryTransfer.Active)
            return Row(DictionaryState.Downloading, DictionaryActions.Pause | DictionaryActions.Cancel);
        if (transfer == DictionaryTransfer.Paused)
            return Row(DictionaryState.Paused, DictionaryActions.Resume | DictionaryActions.Cancel);
        if (transfer == DictionaryTransfer.PendingInstall)
            return Row(DictionaryState.PendingInstall, DictionaryActions.RetryInstall | DictionaryActions.Cancel);
        if (installed is null)
            return Row(DictionaryState.NotInstalled, DictionaryActions.Download);

        bool hasUpdate = installed.Size != entry.Size || (installedHash is not null &&
            !string.Equals(installedHash, entry.ArtifactHash, StringComparison.OrdinalIgnoreCase));
        const DictionaryActions common = DictionaryActions.Toggle | DictionaryActions.Delete;
        return hasUpdate
            ? Row(DictionaryState.UpdateAvailable, common | DictionaryActions.Update)
            : Row(installed.Enabled ? DictionaryState.Enabled : DictionaryState.InstalledDisabled,
                common | DictionaryActions.CheckUpdate);
    }

    /// <summary>Returns the two category groups in catalog display order.</summary>
    public static (IReadOnlyList<DictionaryCatalogEntry> General, IReadOnlyList<DictionaryCatalogEntry> ProperNoun)
        Group(IReadOnlyList<DictionaryCatalogEntry> entries) =>
        (entries.Where(entry => entry.Category == DictionaryCategory.General).ToArray(),
         entries.Where(entry => entry.Category == DictionaryCategory.ProperNoun).ToArray());

    /// <summary>Returns the names for the warning only when at least two general dictionaries are enabled.</summary>
    public static IReadOnlyList<string> EnabledGeneralWarning(IReadOnlyList<DictionaryCatalogEntry> entries,
        IReadOnlyList<DictionaryEntry> installed)
    {
        var enabled = installed.Where(item => item.IsUser && item.Enabled).Select(item => item.Name)
            .ToHashSet(StringComparer.OrdinalIgnoreCase);
        var names = entries.Where(entry => entry.Category == DictionaryCategory.General && enabled.Contains(entry.Id))
            .Select(entry => entry.ChineseName).ToArray();
        return names.Length >= 2 ? names : Array.Empty<string>();
    }
}
