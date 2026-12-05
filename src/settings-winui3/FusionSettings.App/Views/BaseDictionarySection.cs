using System.Collections.Generic;
using System.Linq;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

internal sealed class BaseDictionarySection : ContentControl
{
    public BaseDictionarySection(IEnumerable<FrameworkElement> options)
    {
        var option = options.SingleOrDefault() ?? DictionaryControls.Name(new ToggleSwitch
            { Header = "CJK 扩展 B 词库", IsEnabled = false }, "CJK 扩展 B 词库");
        Content = DictionaryControls.Section("基础词库", PageChrome.Note("简体中文基础词库 · 必需"), option);
    }
}
