using System.Collections.Generic;
using System.Linq;
using Fusion.Settings.App.Controls;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

internal sealed class BaseDictionarySection : ContentControl
{
    public BaseDictionarySection(string group, IEnumerable<SettingsRow> rows)
    {
        HorizontalContentAlignment = HorizontalAlignment.Stretch;
        var required = new SettingsRow { Header = "简体中文基础词库", Actions = new TextBlock { Text = "必需" } };
        Content = DictionaryControls.Section(group, rows.Prepend(required).Cast<FrameworkElement>().ToArray());
    }
}
