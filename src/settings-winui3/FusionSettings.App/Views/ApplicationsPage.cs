using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Fusion.Settings.App.Controls;
using Fusion.Settings.App.Services;
using Fusion.Settings.Ipc;
using Fusion.Settings.Model;
using Fusion.Settings.Presentation;
using Fusion.Settings.Workspace;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using P = Fusion.Settings.Presentation.PresentationMap;

namespace Fusion.Settings.App.Views;

public sealed class ApplicationsPage : SettingsPageBase
{
    internal const string PageTag = "applications";

    internal static ComboBox Choice(string[] labels, int index, Action<int> changed)
    {
        var combo = new ComboBox { ItemsSource = labels, SelectedIndex = index, MinWidth = 140 };
        combo.SelectionChanged += (_, _) =>
        {
            if (combo.SelectedIndex >= 0)
                changed(combo.SelectedIndex);
        };
        return combo;
    }

    protected override UIElement BuildContent()
    {
        var page = PageChrome.Create(P.Applications, P.ApplicationHelp, out var body);
        var draft = Workspace.Applications;
        if (draft is null || draft.RequiresReload || Workspace.ApplicationNotice.Length > 0)
        {
            var status = new SettingsRow { Header = Workspace.ApplicationNotice };
            if (draft is null || draft.RequiresReload)
            {
                var reload = new Button { Content = draft is null ? "重试" : P.ReloadRules };
                reload.Click += async (_, _) =>
                {
                    await Workspace.ReloadApplicationsAsync(discard: true);
                    Refresh();
                };
                status.Details = reload;
            }
            body.Children.Add(status);
        }
        if (draft is null)
            return page;

        var enabled = new ToggleSwitch { IsOn = draft.Enabled, OnContent = null, OffContent = null, MinWidth = 0 };
        enabled.Toggled += (_, _) =>
        {
            Workspace.EditApplicationOptions(enabled.IsOn, draft.FirstOnly);
            Refresh();
        };
        var timing = Choice([P.EveryVisit, P.FirstVisit], draft.FirstOnly ? 1 : 0, index =>
        {
            Workspace.EditApplicationOptions(draft.Enabled, index == 1);
            Refresh();
        });
        timing.IsEnabled = draft.Enabled;
        var top = new SettingsRow { Header = P.ApplicationSwitch, Actions = enabled };
        var when = new SettingsRow { Header = P.Timing, Actions = timing };
        top.SetAttention(draft.SwitchChanged ? "未保存" : "");
        when.SetAttention(draft.TimingChanged ? "未保存" : "");
        body.Children.Add(top);
        body.Children.Add(when);

        var rows = new List<FrameworkElement>();
        foreach (var name in draft.Names)
        {
            var builtIn = draft.IsBuiltIn(name);
            var choice = Choice([P.Chinese, P.English, builtIn ? P.DisableRule : P.RemoveRule],
                draft.State(name) switch { ApplicationState.Chinese => 0, ApplicationState.English => 1, _ => 2 },
                i =>
                {
                    Workspace.SetApplication(name, i switch
                    {
                        0 => ApplicationState.Chinese, 1 => ApplicationState.English,
                        _ => builtIn ? ApplicationState.Disabled : null
                    });
                    Refresh();
                });
            var row = new SettingsRow { Header = name, Actions = choice, IsEnabled = draft.Enabled };
            row.SetAttention(draft.Changed(name) ? "未保存" : "");
            if (draft.InvalidName == name)
                row.Caution = P.InvalidApplication;
            rows.Add(row);
        }
        rows.Add(AddRow(draft));
        PageChrome.AddSection(body, P.ApplicationList, null, rows);
        var terminals = new SettingsRow();
        terminals.SetExpandableContent(P.TerminalList, new TextBlock
        {
            Text = string.Join("、", draft.TerminalLabels),
            TextWrapping = TextWrapping.Wrap
        });
        body.Children.Add(terminals);

        foreach (var item in Placements(P.PageInput, P.Applications))
        {
            if (WorkspaceOption.Bind(Workspace, item.Key) is not { } binding)
                continue;
            var labels = item.Placement.EnumLabels!;
            body.Children.Add(BoundOptionRow.Create(Workspace, item, binding, (value, apply) =>
                Choice([labels["No"], labels["Program"]], value.Scalar == "No" ? 0 : 1,
                    i => apply(SettingsValue.Text(i == 0 ? "No" : "Program")))));
        }
        return page;
    }

    private SettingsRow AddRow(ApplicationDraft draft)
    {
        var panel = new StackPanel { Spacing = 8 };
        var name = new TextBox { PlaceholderText = "程序文件名" };
        var recent = draft.Recent.Except(draft.Names, StringComparer.OrdinalIgnoreCase).ToArray();
        if (recent.Length > 0)
        {
            var picker = Choice(recent, -1, i => name.Text = recent[i]);
            picker.PlaceholderText = "最近使用";
            panel.Children.Add(picker);
        }
        panel.Children.Add(name);
        var buttons = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        var browse = new Button { Content = P.Browse };
        browse.Click += async (_, _) =>
        {
            if ((Application.Current as App)?.MainWindow is not { } window)
                return;
            try
            {
                var picker = new Microsoft.Windows.Storage.Pickers.FileOpenPicker(window.AppWindow.Id);
                picker.FileTypeFilter.Add(".exe");
                if (await picker.PickSingleFileAsync() is { Path: { Length: > 0 } path })
                    name.Text = Path.GetFileName(path);
            }
            catch (Exception error)
            {
                Trace.WriteFailure("browse application", error);
            }
        };
        buttons.Children.Add(browse);
        foreach (var state in new[] { ApplicationState.Chinese, ApplicationState.English })
        {
            var add = new Button { Content = state == ApplicationState.Chinese ? P.Chinese : P.English,
                                   IsEnabled = false };
            name.TextChanged += (_, _) => add.IsEnabled = !string.IsNullOrWhiteSpace(name.Text);
            add.Click += (_, _) =>
            {
                Workspace.SetApplication(name.Text.Trim(), state);
                Refresh();
            };
            buttons.Children.Add(add);
        }
        panel.Children.Add(buttons);
        return new SettingsRow { Header = "添加应用", Description = P.RecentHelp, Details = panel,
                                 IsEnabled = draft.Enabled };
    }
}
