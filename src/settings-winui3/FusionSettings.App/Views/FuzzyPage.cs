using Fusion.Settings.Presentation;
using Microsoft.UI.Xaml;

namespace Fusion.Settings.App.Views;

public sealed class FuzzyPage : SettingsPageBase
{
    protected override UIElement BuildContent()
    {
        var page = PageChrome.Create("模糊拼音", "允许把相近的拼音视为相同（如 z/zh）。", out var body);
        AddGroup(body, PresentationMap.PageInput, PresentationMap.FuzzyOptions);
        return page;
    }
}
