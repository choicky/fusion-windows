using System;
using Fusion.Settings.Dictionaries;
using Fusion.Settings.Model;

namespace Fusion.Settings.Tests;

internal static class DictionaryRowStateTests
{
    internal static void Run()
    {
        Harness.Section("dictionary row state, actions, and category warning");
        var entry = Entry("a", DictionaryCategory.General);
        var disabled = new DictionaryEntry("a", "user", false, 10);
        var enabled = disabled with { Enabled = true };
        void Check(DictionaryState state, DictionaryActions actions, DictionaryEntry? installed = null,
            DictionaryTransfer transfer = DictionaryTransfer.Idle, string? hash = null)
        {
            foreach (bool connected in new[] { true, false })
            foreach (bool busy in new[] { false, true })
            {
                var actual = DictionaryRowState.Resolve(entry, installed, hash, transfer, connected, busy);
                string scenario = $"{state} connected={connected} busy={busy}";
                Harness.CheckEqual(state, actual.State, scenario);
                Harness.CheckEqual(actions, actual.Offered, "visible " + scenario);
                var expected = transfer == DictionaryTransfer.Active || (connected && !busy)
                    ? actions : busy ? DictionaryActions.None : actions & DictionaryActions.Cancel;
                Harness.CheckEqual(expected, actual.Actions, "usable " + scenario);
            }
        }
        var installing = DictionaryRowState.Resolve(entry, null, null, DictionaryTransfer.Active,
            connected: true, busy: true, installing: true);
        Harness.Check(installing.Offers(DictionaryActions.Pause | DictionaryActions.Cancel) &&
            installing.Actions == DictionaryActions.None, "install keeps disabled controls");

        const DictionaryActions installedActions = DictionaryActions.Toggle | DictionaryActions.Delete;
        Check(DictionaryState.NotInstalled, DictionaryActions.Download);
        Check(DictionaryState.Downloading, DictionaryActions.Pause | DictionaryActions.Cancel,
            transfer: DictionaryTransfer.Active);
        Check(DictionaryState.Paused, DictionaryActions.Resume | DictionaryActions.Cancel,
            disabled, DictionaryTransfer.Paused);
        Check(DictionaryState.InstalledDisabled, installedActions | DictionaryActions.CheckUpdate, disabled);
        Check(DictionaryState.Enabled, installedActions | DictionaryActions.CheckUpdate, enabled);
        Check(DictionaryState.UpdateAvailable, installedActions | DictionaryActions.Update, enabled with { Size = 9 });
        Check(DictionaryState.UpdateAvailable, installedActions | DictionaryActions.Update, enabled, hash: "old-hash");
        Check(DictionaryState.Enabled, installedActions | DictionaryActions.CheckUpdate, enabled, hash: entry.ArtifactHash);

        foreach (var transfer in new[] { DictionaryTransfer.Active, DictionaryTransfer.Paused, DictionaryTransfer.PendingInstall })
        {
            Harness.Check(DictionaryRowState.ShowInMore(null, transfer), "visible on parent during transfer");
            Harness.Check(!DictionaryRowState.ShowInMore(disabled, transfer), "update is listed only under installed");
            var state = DictionaryRowState.Resolve(entry, null, null, transfer, true);
            Harness.Check(!state.Allows(DictionaryActions.Download), "no second download");
        }
        Check(DictionaryState.PendingInstall, DictionaryActions.RetryInstall | DictionaryActions.Cancel,
            transfer: DictionaryTransfer.PendingInstall);
        using var progress = new DictionaryProgress(entry.Id);
        long first = 0;
        void Observe(long value) => first = value;
        progress.Changed += Observe;
        progress.Report(3);
        progress.Changed -= Observe;
        progress.Report(5);
        Harness.Check(first == 3 && progress.Bytes == 5, "next page resumes at latest progress");
        progress.Pause();
        Harness.Check(progress.PauseToken.IsCancellationRequested && !progress.CancelToken.IsCancellationRequested,
            "pause belongs to the shared transfer");
        progress.Cancel();
        Harness.Check(progress.CancelToken.IsCancellationRequested, "cancel from the other page");

        var another = Entry("b", DictionaryCategory.General);
        var proper = Entry("z", DictionaryCategory.ProperNoun);
        var groups = DictionaryRowState.Group([proper, another, entry]);
        Harness.CheckEqual("b,a", string.Join(',', System.Linq.Enumerable.Select(groups.General, item => item.Id)),
            "general grouping follows the catalog order and category, independent of id");
        Harness.CheckEqual("z", System.Linq.Enumerable.Single(groups.ProperNoun).Id,
            "proper noun grouping follows the category");
        var second = enabled with { Name = "b" };
        var wiki = enabled with { Name = "z" };
        Harness.CheckEqual(0, DictionaryRowState.EnabledGeneralWarning([entry, another, proper], [enabled, wiki]).Count,
            "proper nouns do not count towards the general warning");
        Harness.CheckEqual(0, DictionaryRowState.EnabledGeneralWarning([entry, another], [enabled, second with { Enabled = false }]).Count,
            "disabled general dictionaries do not count");
        var warning = DictionaryRowState.EnabledGeneralWarning([entry, another, proper], [enabled, second, wiki]);
        Harness.CheckEqual("a,b", string.Join(',', warning), "warning names only enabled general catalog entries");
    }

    private static DictionaryCatalogEntry Entry(string id, DictionaryCategory category)
    {
        var url = new Uri("https://example.com");
        return new(id, id, 10, 1, "License", url, id + ".dict", "hash", id + ".LICENSE", "hash",
            id + ".NOTICE", "hash", id, id, category, url, "revision", "attribution", "limitations", "modification");
    }
}
