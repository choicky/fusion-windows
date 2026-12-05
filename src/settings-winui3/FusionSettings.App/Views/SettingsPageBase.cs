using System;
using System.Collections.Generic;
using System.Linq;
using Fusion.Settings.App.Controls;
using Fusion.Settings.Presentation;
using Fusion.Settings.Workspace;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

/// <summary>Builds a page from the shared workspace each time it opens.</summary>
public abstract class SettingsPageBase : Page
{
    protected SettingsWorkspace Workspace { get; private set; } = null!;

    public void Initialize(SettingsWorkspace workspace)
    {
        Workspace = workspace;
        Refresh();
    }

    public Action<string>? NavigateRequested { get; set; }

    protected virtual bool CanRefresh => true;

    public void Refresh()
    {
        if (CanRefresh)
            Content = BuildContent();
    }

    protected abstract UIElement BuildContent();

    protected IEnumerable<PresentedRow> Placements(string entry, string section) =>
        PresentationMap.RowsFor(entry, WorkspaceOption.Keys(Workspace))
            .Where(row => row.Placement.Section == section)
            .OrderBy(row => row.Placement.Order);

    protected SettingsRow? Setting(PresentedRow mapped, string? targetPage = null)
    {
        if (mapped.Form == OptionDisplayForm.StatusOnly)
            return new SettingsRow { Header = mapped.Placement.Label!, Description = mapped.Placement.Help! };

        if (mapped.Form == OptionDisplayForm.SecondLevelPage)
            return targetPage is null ? null :
                Link(mapped.Placement.Label!, mapped.Placement.Help ?? string.Empty, "设置…", targetPage);

        var binding = WorkspaceOption.Bind(Workspace, mapped.Key);
        return binding is null || mapped.Form == OptionDisplayForm.PresetCheckbox ? null
            : BoundOptionRow.Create(Workspace, mapped, binding);
    }

    protected IEnumerable<SettingsRow> Rows(string entry, string section) =>
        Placements(entry, section).Select(row => Setting(row)).OfType<SettingsRow>();

    protected void AddGroup(StackPanel body, string entry, string section) =>
        PageChrome.AddSection(body, section, null, Rows(entry, section));

    protected void AddAdvanced(StackPanel body, string entry, params FrameworkElement[] extra)
    {
        var content = new StackPanel { Spacing = 8 };
        foreach (var row in extra)
            content.Children.Add(row);
        foreach (var row in Rows(entry, PresentationMap.Advanced))
            content.Children.Add(row);

        var other = Rows(entry, PresentationMap.Other).ToArray();
        if (other.Length > 0)
            PageChrome.AddSection(content, PresentationMap.Other, null, other);
        if (content.Children.Count > 0)
            body.Children.Add(Expandable(PresentationMap.Advanced, content));
    }

    protected static SettingsRow Expandable(string label, FrameworkElement content)
    {
        var row = new SettingsRow();
        row.SetExpandableContent(label, content);
        return row;
    }

    protected SettingsRow Link(string title, string description, string buttonText, string target)
    {
        var button = new Button { Content = buttonText };
        button.Click += (_, _) => NavigateRequested?.Invoke(target);
        return new SettingsRow { Header = title, Description = description, Actions = button };
    }

    protected static string MethodLabel(string name) => name switch
    {
        "pinyin" => "全拼",
        "shuangpin" => "双拼",
        _ => name,
    };
}
