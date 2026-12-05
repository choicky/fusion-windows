using Fusion.Settings.App.Controls;
using Fusion.Settings.Workspace;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

internal sealed class BaseDictionarySection : ContentControl
{
    public BaseDictionarySection(SettingsWorkspace workspace)
    {
        HorizontalContentAlignment = Microsoft.UI.Xaml.HorizontalAlignment.Stretch;
        Content = DictionaryControls.Section("基础词库",
            new SettingsRow { Header = "简体中文基础词库", Actions = new TextBlock { Text = "必需" } },
            DictionaryControls.ConfigurationRow(workspace, "ExtBEnabled",
                "收录不常用的生僻字（扩展 B 区及以后）。一般无需开启。"));
    }
}
