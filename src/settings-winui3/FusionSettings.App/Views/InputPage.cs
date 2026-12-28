using System;
using System.Linq;
using System.Collections.Generic;
using Fusion.Settings.App.Controls;
using Fusion.Settings.Presentation;
using Fusion.Settings.Workspace;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

public sealed class InputPage : SettingsPageBase
{
    private const string Entry = PresentationMap.PageInput;
    internal const string FuzzyTag = "fuzzy";

    private void AddOutputRows(List<FrameworkElement> rows)
    {
        var draft = Workspace.Output;
        var toggle = new ToggleSwitch
        {
            IsOn = draft?.Enabled == true, OnContent = null, OffContent = null, MinWidth = 0,
            IsEnabled = draft is { RequiresReload: false, Problem.Length: 0 }
        };
        var row = new SettingsRow { Header = PresentationMap.Traditional, Actions = toggle };
        row.SetAttention(draft?.SwitchChanged == true ? "未保存" : "");
        rows.Add(row);
        if (Workspace.OutputNotice.Length != 0)
            row.Caution = Workspace.OutputNotice;
        if (draft is null || draft.RequiresReload)
        {
            var reload = new Button { Content = draft is null ? "重试" : PresentationMap.ReloadOutput };
            reload.Click += async (_, _) =>
            {
                await Workspace.ReloadOutputAsync(discard: true);
                Refresh();
            };
            row.Details = reload;
            return;
        }
        toggle.Toggled += (_, _) =>
        {
            Workspace.EditOutput(toggle.IsOn, draft.Profile);
            Refresh();
        };
        var profile = ApplicationsPage.Choice(draft.Profiles,
            draft.Problem.Length > 0 && !draft.ProfileChanged ? -1 : draft.Profile, index =>
            {
                Workspace.EditOutput(draft.Enabled, index);
                Refresh();
            });
        profile.PlaceholderText = "请选择";
        var standard = new SettingsRow { Header = PresentationMap.Standard };
        if (!draft.Enabled)
            standard.Description = "打开“输出繁体中文”后可用";
        if (!draft.Enabled && draft.Problem.Length > 0)
        {
            // The Host refuses to enable an invalid configuration until a profile is chosen and saved.
            profile.Header = "重新选择繁体标准以修复设置";
            row.Details = profile;
            standard.IsEnabled = false;
        }
        else
        {
            profile.IsEnabled = draft.Enabled;
            standard.Actions = profile;
        }
        standard.SetAttention(draft.ProfileChanged ? "未保存" : "");
        rows.Add(standard);
    }

    private IEnumerable<SettingsRow> CandidateRows()
    {
        var items = Placements(Entry, PresentationMap.InputCandidates).ToArray();
        var controller = items.FirstOrDefault(item => item.Key == PresentationMap.PredictionKey);
        var options = items.Where(item => controller != null && item.Dependency?.Controller == controller.Key).ToArray();
        foreach (var item in items)
        {
            if (options.Contains(item) || Setting(item) is not { } row)
                continue;
            if (item == controller && options.Length > 0)
            {
                var panel = new StackPanel { Spacing = 8 };
                foreach (var option in options)
                    if (Setting(option) is { } child)
                        panel.Children.Add(child);
                row.SetExpandableContent(PresentationMap.PredictionOptions, panel,
                    PresentationMap.ExpandPredictionOptions(options, key => WorkspaceOption.Bind(Workspace, key)?.HasChanges == true));
            }
            yield return row;
        }
    }

    protected override UIElement BuildContent()
    {
        var page = PageChrome.Create("输入", "打字时怎么工作", out var body);
        var methodList = new StackPanel { Spacing = 8 };
        var methods = Workspace.Methods;
        bool rendering = false;
        var full = Radio("pinyin");
        var doublePin = Radio("shuangpin");
        var fullRow = new SettingsRow { Header = "全拼", LeadingControl = full };
        var doubleRow = new SettingsRow { Header = "双拼", LeadingControl = doublePin };
        bool pendingScheme = false;

        var profile = Placements(Entry, PresentationMap.InputMethods)
            .FirstOrDefault(row => row.Key.Name == "ShuangpinProfile");
        if (profile is not null && WorkspaceOption.Bind(Workspace, profile.Key) is { } scheme)
            BoundOptionRow.Create(Workspace, profile, scheme, targetRow: doubleRow, renderPending: dirty =>
            {
                pendingScheme = dirty;
                RenderDoubleAttention();
            });

        var rows = new List<FrameworkElement> { fullRow, doubleRow };
        foreach (var row in Placements(Entry, PresentationMap.InputMethods).Where(row => row != profile))
        {
            if (row.Key.Name == "Chttrans")
                continue;
            if (Setting(row) is { } setting)
                rows.Add(setting);
        }

        AddOutputRows(rows);
        PageChrome.AddSection(body, PresentationMap.InputMethods, "选择打字方式。双拼后面直接选方案。",
            rows);
        PageChrome.AddSection(body, PresentationMap.InputCandidates, null, CandidateRows());
        body.Children.Add(Link("模糊拼音", PresentationMap.FuzzyPageHelp, "设置…", FuzzyTag));
        var stateRows = new List<FrameworkElement>();
        foreach (var item in Placements(Entry, PresentationMap.InputState))
        {
            if (item.Key.Name == "Behavior/ActiveByDefault" &&
                WorkspaceOption.Bind(Workspace, item.Key) is { } binding)
            {
                stateRows.Add(BoundOptionRow.Create(Workspace, item, binding, (value, apply) =>
                {
                    var panel = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
                    var labels = item.Placement.EnumLabels!;
                    var choice = ApplicationsPage.Choice([labels["True"], labels["False"]],
                        value.Scalar == "True" ? 0 : 1, i => apply(Fusion.Settings.Model.SettingsValue.Text((i == 0).ToString())));
                    panel.Children.Add(choice);
                    var restore = new Button { Content = "恢复默认" };
                    restore.Click += (_, _) => choice.SelectedIndex = binding.Description.DefaultValue.Scalar == "True" ? 0 : 1;
                    panel.Children.Add(restore);
                    return panel;
                }));
            }
            else if (Setting(item) is { } control)
                stateRows.Add(control);
        }
        var applications = Link(PresentationMap.Applications, Workspace.Applications is { } draft
            ? PresentationMap.ApplicationCount(draft.Count) : Workspace.ApplicationNotice,
            "设置…", ApplicationsPage.PageTag);
        applications.SetAttention(Workspace.Applications?.HasChanges == true ? "未保存" : "");
        stateRows.Insert(Math.Min(2, stateRows.Count), applications);
        PageChrome.AddSection(body, PresentationMap.InputState, null, stateRows);
        AddGroup(body, Entry, PresentationMap.InputPreedit);
        AddAdvanced(body, Entry, Expandable("输入法列表与顺序", methodList));

        void RenderDoubleAttention()
        {
            var pending = pendingScheme || methods is { HasChanges: true, Active: "shuangpin" };
            doubleRow.SetAttention(pending ? "未保存" : string.Empty);
        }

        void RenderMethods()
        {
            rendering = true;
            full.IsChecked = methods?.Active == "pinyin";
            doublePin.IsChecked = methods?.Active == "shuangpin";
            var dirty = methods?.HasChanges == true;
            fullRow.SetAttention(dirty && full.IsChecked == true ? "未保存" : string.Empty);
            RenderDoubleAttention();
            rendering = false;

            methodList.Children.Clear();
            if (methods is null)
            {
                methodList.Children.Add(new SettingsRow { Header = "输入法列表暂不可用", Description = "连接输入法后台后重试。" });
                return;
            }

            for (int index = 0; index < methods.Enabled.Count; index++)
            {
                int position = index;
                string name = methods.Enabled[index];
                var actions = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 };
                actions.Children.Add(ActionButton("上移", index > 0, () => Workspace.MoveMethod(position, position - 1)));
                actions.Children.Add(ActionButton("下移", index + 1 < methods.Enabled.Count, () => Workspace.MoveMethod(position, position + 1)));
                actions.Children.Add(ActionButton("移除", methods.Enabled.Count > 1, () => Workspace.RemoveMethod(name)));
                methodList.Children.Add(new SettingsRow { Header = MethodLabel(name), Secondary = index == 0 ? "当前" : string.Empty, Actions = actions });
            }

            foreach (string name in methods.Available.Where(name => !methods.IsEnabled(name)))
                methodList.Children.Add(new SettingsRow { Header = MethodLabel(name), Actions = ActionButton("添加", true, () => Workspace.AddMethod(name)) });
        }

        Button ActionButton(string label, bool enabled, Func<bool> action)
        {
            var button = new Button { Content = label, IsEnabled = enabled };
            button.Click += (_, _) =>
            {
                if (action())
                    RenderMethods();
            };
            return button;
        }

        RadioButton Radio(string method)
        {
            var button = new RadioButton
            {
                GroupName = "input-method",
                IsEnabled = methods?.IsAvailable(method) == true,
                MinWidth = 0,
            };
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(button, MethodLabel(method));
            return button;
        }

        full.Checked += (_, _) => ChangeMethod("pinyin");
        doublePin.Checked += (_, _) => ChangeMethod("shuangpin");
        RenderMethods();
        return page;

        void ChangeMethod(string method)
        {
            if (!rendering && Workspace.SelectMethod(method))
                RenderMethods();
        }
    }
}
