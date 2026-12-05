using System;
using System.Globalization;
using System.IO;
using Fusion.Settings.App.Controls;
using Fusion.Settings.App.Services;
using Fusion.Settings.Dictionaries;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

internal sealed class EnglishDictionarySection : ContentControl
{
    public EnglishDictionarySection(string group, SettingsRow row)
    {
        try
        {
            var count = EnglishLexicon.CountEntries(Path.Combine(DictionaryPageSession.PackageRoot, EnglishLexicon.PackagePath));
            row.Secondary = string.Create(CultureInfo.CurrentCulture, $"内置 · {count:N0} 条");
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            row.Secondary = "内置 · 无法读取词条数";
        }

        HorizontalContentAlignment = HorizontalAlignment.Stretch;
        Content = DictionaryControls.Section(group, row);
    }
}
