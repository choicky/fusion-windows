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
/// Host mutations are offered only with a current Host list.
/// </summary>
public readonly record struct DictionaryRowState(DictionaryState State, DictionaryActions Actions)
{
    // Updates already have a row in the installed section.
    public static bool ShowInMore(DictionaryEntry? installed, DictionaryTransfer transfer) =>
        installed is null && transfer != DictionaryTransfer.Idle;

    public bool Allows(DictionaryActions action) => (Actions & action) == action;

    public static DictionaryRowState Resolve(DictionaryCatalogEntry entry, DictionaryEntry? installed,
        string? installedHash, DictionaryTransfer transfer, bool connected)
    {
        if (transfer == DictionaryTransfer.Active)
            return new(DictionaryState.Downloading, DictionaryActions.Pause | DictionaryActions.Cancel);
        if (transfer == DictionaryTransfer.Paused)
            return new(DictionaryState.Paused, DictionaryActions.Cancel |
                (connected ? DictionaryActions.Resume : DictionaryActions.None));
        if (transfer == DictionaryTransfer.PendingInstall)
            return new(DictionaryState.PendingInstall, DictionaryActions.Cancel |
                (connected ? DictionaryActions.RetryInstall : DictionaryActions.None));
        if (installed is null)
            return new(DictionaryState.NotInstalled, connected ? DictionaryActions.Download : DictionaryActions.None);

        bool hasUpdate = installed.Size != entry.Size || (installedHash is not null &&
            !string.Equals(installedHash, entry.ArtifactHash, StringComparison.OrdinalIgnoreCase));
        var actions = connected ? DictionaryActions.Toggle | DictionaryActions.Delete : DictionaryActions.None;
        return hasUpdate
            ? new(DictionaryState.UpdateAvailable, actions | (connected ? DictionaryActions.Update : DictionaryActions.None))
            : new(installed.Enabled ? DictionaryState.Enabled : DictionaryState.InstalledDisabled,
                actions | (connected ? DictionaryActions.CheckUpdate : DictionaryActions.None));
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
