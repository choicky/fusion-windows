using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using Fusion.Settings.App.Services;
using Fusion.Settings.Dictionaries;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

internal sealed class EnglishDictionarySection : ContentControl
{
    public EnglishDictionarySection(IEnumerable<FrameworkElement> options)
    {
        string detail;
        try
        {
            int count = EnglishLexicon.CountEntries(Path.Combine(DictionaryPageSession.PackageRoot, EnglishLexicon.PackagePath));
            detail = string.Create(CultureInfo.CurrentCulture, $"内置 · {count:N0} 条");
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            detail = "内置 · 无法读取词条数";
        }

        const string label = "英文词汇 / Fusion 英文基础词库";
        var option = options.SingleOrDefault() ?? DictionaryControls.Name(new ToggleSwitch
            { Header = label, IsEnabled = false }, label);
        Content = DictionaryControls.Section("中英混合输入", option, PageChrome.Note(detail));
    }
}
