using Fusion.Settings.App.Controls;
using Fusion.Settings.Presentation;
using Microsoft.UI.Xaml;

namespace Fusion.Settings.App.Views;

public sealed class AuxiliaryFilterPage : SettingsPageBase
{
    protected override UIElement BuildContent()
    {
        var page = PageChrome.Create("辅助筛选", "墨奇 / 笔画", out var body);
        body.Children.Add(new SettingsRow
        {
            Header = "怎么筛选",
            Description = "出现候选后按触发键，再输入辅助码收窄候选。",
        });
        foreach (var row in Rows(PresentationMap.PageAuxiliary, PresentationMap.AuxiliaryGroup))
            body.Children.Add(row);
        AddAdvanced(body, PresentationMap.PageAuxiliary);
        return page;
    }
}
