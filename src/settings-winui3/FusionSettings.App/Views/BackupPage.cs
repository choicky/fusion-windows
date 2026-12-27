using Fusion.Settings.App.Controls;
using Microsoft.UI.Xaml;

namespace Fusion.Settings.App.Views;

public sealed class BackupPage : SettingsPageBase
{
    protected override UIElement BuildContent()
    {
        var page = PageChrome.Create("备份与恢复", "设置、学过的词和短语", out var body);
        new BackupSection(Workspace, this).AddTo(body);
        return page;
    }
}
