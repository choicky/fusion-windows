using Fusion.Settings.Presentation;
using Microsoft.UI.Xaml;

namespace Fusion.Settings.App.Views;

public sealed class FuzzyPage : SettingsPageBase
{
    protected override UIElement BuildContent()
    {
        var page = PageChrome.Create("模糊拼音", PresentationMap.FuzzyPageHelp, out var body);
        AddGroup(body, PresentationMap.PageInput, PresentationMap.FuzzyOptions);
        return page;
    }
}
