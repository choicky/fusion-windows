using Fusion.Settings.App.Controls;
using Fusion.Settings.App.Services;
using Fusion.Settings.Model;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

internal sealed class UserDictionaryRow : ContentControl
{
    public UserDictionaryRow(DictionaryPageSession session, DictionaryEntry entry)
    {
        var actions = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        var toggle = DictionaryControls.Toggle(session, entry, entry.Name);
        toggle.IsEnabled = !session.Busy;
        actions.Children.Add(toggle);
        actions.Children.Add(DictionaryControls.Overflow(entry.Name, DictionaryControls.MenuItem("删除…",
            () => DictionaryControls.DeleteAsync(session, XamlRoot, entry, entry.Name,
                "删除后无法恢复，需要重新导入。"), !session.Busy)));
        HorizontalContentAlignment = Microsoft.UI.Xaml.HorizontalAlignment.Stretch;
        Content = new SettingsRow { Header = entry.Name, Secondary = entry.SizeLabel, Actions = actions };
    }
}
