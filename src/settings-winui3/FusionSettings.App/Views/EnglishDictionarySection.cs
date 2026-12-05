using System;
using Fusion.Settings.Workspace;
using System.Globalization;
using System.IO;
using Fusion.Settings.App.Services;
using Fusion.Settings.Dictionaries;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

internal sealed class EnglishDictionarySection : ContentControl
{
    public EnglishDictionarySection(SettingsWorkspace workspace)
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

        HorizontalContentAlignment = Microsoft.UI.Xaml.HorizontalAlignment.Stretch;
        Content = DictionaryControls.Section("中英混合输入", DictionaryControls.ConfigurationRow(
            workspace, "SpellEnabled", "打开后，英文单词会出现在候选中，也能和拼音组成中英混合的词，例如“我想买iPhone”。", detail));
    }
}
