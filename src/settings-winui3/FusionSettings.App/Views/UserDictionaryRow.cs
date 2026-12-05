using Fusion.Settings.App.Services;
using Fusion.Settings.Model;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

internal sealed class UserDictionaryRow : ContentControl
{
    public UserDictionaryRow(DictionaryPageSession session, DictionaryEntry entry)
    {
        var row = new StackPanel { Spacing = 4 };
        row.Children.Add(PageChrome.Note($"{entry.Name} · {entry.SizeLabel}"));
        var actions = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        var toggle = DictionaryControls.Toggle(session, entry, entry.Name);
        toggle.IsEnabled = !session.Busy;
        actions.Children.Add(toggle);
        actions.Children.Add(DictionaryControls.Button("删除", entry.Name + " 删除",
            () => DictionaryControls.DeleteAsync(session, XamlRoot, entry, entry.Name), !session.Busy));
        row.Children.Add(actions);
        Content = row;
    }
}
