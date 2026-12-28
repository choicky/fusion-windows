using Fusion.Settings.App.Controls;
using Fusion.Settings.Presentation;
using Microsoft.UI.Xaml;

namespace Fusion.Settings.App.Views;

public sealed class MixedInputPage : SettingsPageBase
{
    protected override UIElement BuildContent()
    {
        var page = PageChrome.Create("中英混输", "在同一条候选中输入中文和英文。", out var body);
        body.Children.Add(new SettingsRow { Header = "示例", Description = "输入 woxiangmaiiphone 得到“我想买iPhone”。" });
        foreach (var row in Rows(PresentationMap.PageMixed, PresentationMap.MixedGroup))
            body.Children.Add(row);
        body.Children.Add(new SettingsRow
        {
            Header = "全拼以 i/u/v 开头的字母候选",
            Description = PresentationMap.MixedLettersHelp,
        });
        AddAdvanced(body, PresentationMap.PageMixed);
        return page;
    }
}
