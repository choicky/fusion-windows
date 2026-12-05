using System;
using System.Linq;
using Fusion.Settings.App.Services;
using Fusion.Settings.Dictionaries;
using Fusion.Settings.Model;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

internal sealed class CatalogDictionarySection : ContentControl
{
    // Short recommendation from fusion-controller/docs/dictionary-v1.2.0-measurement.md, M1(d).
    private const string Recommendation = "同时启用多个通用词库会多占内存、拖慢加载，候选几乎没有改善。";

    public CatalogDictionarySection(DictionaryPageSession session)
    {
        var recommendation = DictionaryControls.Name(new InfoBar
        {
            IsOpen = true,
            IsClosable = false,
            Message = Recommendation,
        }, "通用词库使用建议");
        var groups = DictionaryRowState.Group(session.Catalog.Entries);
        var generalRows = groups.General.Select(entry => new CatalogDictionaryRow(session, entry)).ToArray();
        var properRows = groups.ProperNoun.Select(entry => new CatalogDictionaryRow(session, entry)).ToArray();
        var contents = new StackPanel { Spacing = 8 };
        if (generalRows.Length > 0)
        {
            contents.Children.Add(DictionaryControls.Heading("通用词库（建议只启用一个）"));
            contents.Children.Add(recommendation);
            foreach (var row in generalRows)
                contents.Children.Add(row);
        }
        if (properRows.Length > 0)
        {
            contents.Children.Add(DictionaryControls.Heading("专有名词词库（可选补充）"));
            foreach (var row in properRows)
                contents.Children.Add(row);
        }
        if (generalRows.Length + properRows.Length == 0)
            contents.Children.Add(PageChrome.Note("没有可用的第三方词库。"));

        void Render()
        {
            var enabled = DictionaryRowState.EnabledGeneralWarning(groups.General,
                session.Installed?.Entries ?? Array.Empty<DictionaryEntry>());
            recommendation.Severity = enabled.Count > 0 ? InfoBarSeverity.Warning : InfoBarSeverity.Informational;
            recommendation.Title = enabled.Count > 0 ? "已启用多个通用词库：" + string.Join("、", enabled) : string.Empty;
            foreach (var row in generalRows.Concat(properRows))
                row.RenderState();
        }

        Loaded += (_, _) => { session.Changed += Render; Render(); };
        Unloaded += (_, _) => session.Changed -= Render;
        HorizontalContentAlignment = HorizontalAlignment.Stretch;
        Content = DictionaryControls.Section("第三方词库", contents);
        Render();
    }
}
