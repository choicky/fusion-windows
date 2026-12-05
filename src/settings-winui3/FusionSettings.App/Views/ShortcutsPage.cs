using Fusion.Settings.App.Controls;
using Fusion.Settings.Presentation;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

public sealed class ShortcutsPage : SettingsPageBase
{
    private const string Entry = PresentationMap.PageKeys;

    protected override UIElement BuildContent()
    {
        var page = PageChrome.Create("快捷键", "所有按键一处可查", out var body);
        ShortcutPresetsSection.AddTo(body, Workspace, PresentationMap.KeysLanguage);
        body.Children.Add(new SettingsRow
        {
            Header = "当前限制",
            Description = PresentationMap.ShortcutLimitations,
            Actions = new HyperlinkButton
            {
                Content = "使用指南",
                NavigateUri = new System.Uri(PresentationMap.LoneShiftGuide),
            },
        });
        ShortcutPresetsSection.AddTo(body, Workspace, PresentationMap.KeysPaging);
        ShortcutPresetsSection.AddTo(body, Workspace, PresentationMap.KeysCandidates);
        AddGroup(body, Entry, PresentationMap.KeysFunctions);
        AddGroup(body, Entry, PresentationMap.KeysSwitch);
        var custom = new StackPanel { Spacing = 8 };
        foreach (var row in Rows(Entry, PresentationMap.KeysCustom))
            custom.Children.Add(row);
        if (custom.Children.Count > 0)
            body.Children.Add(Expandable(PresentationMap.KeysCustom, custom));
        AddAdvanced(body, Entry);
        return page;
    }
}
