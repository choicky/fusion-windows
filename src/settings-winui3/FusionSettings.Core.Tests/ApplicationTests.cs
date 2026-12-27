using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Fusion.Settings.Ipc;
using Fusion.Settings.Model;
using Fusion.Settings.Presentation;
using Fusion.Settings.Workspace;
using P = Fusion.Settings.Presentation.PresentationMap;

namespace Fusion.Settings.Tests;

internal static class ApplicationTests
{
    internal static async Task RunAsync(string endpoint, CancellationToken token)
    {
        Harness.Section("application state placements and draft");
        var workspace = new SettingsWorkspace(endpoint);
        Harness.Check(await workspace.InitializeAsync(token), "global schema loaded");
        Harness.Check(await workspace.ReloadApplicationsAsync(token: token), "application schema loaded");
        await workspace.ReloadOutputAsync(token: token);
        Harness.Check(workspace.Output is { Enabled: false, Problem.Length: 0 }, "output workspace loaded");
        workspace.EditOutput(true, 1);
        Harness.Check(workspace.PendingChangeCount == 2, "output switch and standard share Save");
        workspace.Discard();
        Harness.Check(!workspace.HasChanges && workspace.Output is { Enabled: false, Profile: 0 },
            "discard restores both output fields");
        var draft = workspace.Applications!;
        Harness.Check(draft.Enabled && !draft.FirstOnly && draft.Defaults.Enabled &&
            !draft.Defaults.FirstOnly, "options and defaults from Host");
        Harness.Check(!draft.Names.Contains("conhost.exe") && draft.IsBuiltIn("CONHOST.EXE"),
            "unused terminals hidden, case-insensitive");
        Harness.Check(draft.TerminalLabels.Count == 14 && draft.TerminalLabels.Contains("Xshell") &&
            draft.TerminalLabels.Contains("ConEmu 和 Cmder") && draft.TerminalLabels.Contains("KiTTY"),
            "terminal families are shown once, including unused entries");
        foreach (var name in new[] { "XshellCore.exe", "ConEmu64.exe", "ConEmu.exe", "MobaXterm.exe",
            "SecureCRT.exe", "Tabby.exe", "WindTerm.exe", "kitty.exe", "kitty_portable.exe", "Hyper.exe" })
            Harness.Check(draft.IsBuiltIn(name) && draft.State(name) == ApplicationState.English &&
                !draft.Names.Contains(name), "unused terminal defaults to English without an editable row");
        Harness.Check(!draft.IsBuiltIn("conemu64.exe.bak") && !draft.IsBuiltIn("klink.exe"),
            "exact executable names only");
        workspace.SetApplication("XshellCore.exe", ApplicationState.Chinese);
        await workspace.SaveAsync(token);
        Harness.Check(await workspace.ReloadApplicationsAsync(token: token) &&
            workspace.Applications!.State("XSHELLCORE.EXE") == ApplicationState.Chinese,
            "explicit Chinese rule survives built-in default and reload");
        workspace.SetApplication("XshellCore.exe", null);
        await workspace.SaveAsync(token);
        draft = workspace.Applications!;
        Harness.Check(!workspace.HasChanges && draft.State("XshellCore.exe") == ApplicationState.English,
            "removing the override restores the terminal default");
        var rows = P.RowsFor(P.PageInput, WorkspaceOption.Keys(workspace)).ToArray();
        var group = rows.Where(row => row.Placement.Section == "中英文状态")
            .OrderBy(row => row.Placement.Order).ToArray();
        Harness.CheckEqual("默认状态|切换状态时影响|中英文切换键",
            string.Join("|", group.Select(row => row.Placement.Label)), "state labels");
        Harness.Check(group.Last().IsSecondary, "switch shortcut is a shared row");
        Harness.Check(rows.Single(row => row.Key.Name == "SwitchInputMethodBehavior")
            .Placement.Section == P.InputPreedit, "unfinished input moved to display");
        var reset = rows.Single(row => row.Placement.Section == P.Applications);
        Harness.Check(reset.Dependency?.Controller == group[1].Key &&
            reset.Dependency.DisabledValue == "All" && reset.Dependency.Reason == P.AllShared,
            "sharing all disables reset with an explanation");
        var initial = WorkspaceOption.Bind(workspace, group[0].Key)!;
        Harness.Check(initial.TrySet(SettingsValue.Text("False")), "edit default");
        Harness.Check(initial.TrySet(initial.Description.DefaultValue) && initial.Value.Scalar == "True",
            "restore Chinese from Host schema");
        workspace.Discard();
        Harness.Check(workspace.EditApplicationOptions(false, true) && !draft.Enabled &&
            draft.TimingChanged && draft.SwitchChanged, "per-application controls disabled");
        workspace.Discard();
        Harness.Check(!workspace.HasChanges && draft.Enabled && !draft.FirstOnly, "discard options");
        workspace.SetApplication("bad/name.exe", ApplicationState.Chinese);
        await workspace.SaveAsync(token);
        Harness.Check(draft.InvalidName is not null && workspace.HasChanges,
            "Host refusal identifies invalid row and keeps draft");
        workspace.Discard();

        Harness.Section("application state conditional save and explicit refresh");
        var peer = new SettingsWorkspace(endpoint);
        Harness.Check(await peer.ReloadApplicationsAsync(token: token), "second draft");
        workspace.SetApplication("conhost.exe", ApplicationState.Disabled);
        workspace.SetApplication("Example.exe", ApplicationState.English);
        Harness.Check(draft.Count == 1 && workspace.HasChanges, "count excludes disabled rows");
        await workspace.SaveAsync(token);
        Harness.Check(!workspace.HasChanges, "shared save clears pending changes");
        peer.EditApplicationOptions(true, true);
        await peer.SaveAsync(token);
        Harness.Check(peer.HasChanges && peer.Applications!.RequiresReload &&
            peer.ApplicationNotice == P.ApplicationConflict, "conflict keeps edits");
        Harness.Check(!await peer.ReloadApplicationsAsync(token: token), "no implicit discard");
        Harness.Check(await peer.ReloadApplicationsAsync(true, token) && !peer.HasChanges &&
            peer.Applications!.State("example.EXE") == ApplicationState.English, "explicit refresh");
        peer.SetApplication("Example.exe", null);
        peer.SetApplication("conhost.exe", null);
        await peer.SaveAsync(token);
        Harness.Check(!peer.HasChanges && peer.Applications!.State("conhost.exe") == ApplicationState.English,
            "save after refresh restores built-in and removes user row");
    }
}
