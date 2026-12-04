using System;
using System.Linq;
using Fusion.Settings.App.Services;
using Fusion.Settings.Dictionaries;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

internal sealed class CatalogDictionarySection : ContentControl
{
    // Owner wording from fusion-controller/docs/dictionary-v1.2.0-measurement.md, M1(d).
    private const string Recommendation =
        "通用词库（雾凇、白霜、万象、自定义拼音词库）建议只启用其中一个。同时启用多个通用词库会多占内存、拖慢加载，而候选几乎没有改善。中文维基收录人名、地名、作品名等专有名词，可与一个通用词库同时启用，作为补充。";

    public CatalogDictionarySection(DictionaryPageSession session)
    {
        var recommendation = DictionaryControls.Name(new InfoBar
        {
            IsOpen = true,
            IsClosable = false,
            Message = Recommendation,
        }, "第三方词库使用建议");
        var rows = session.Catalog.Entries.Select(entry => new CatalogDictionaryRow(session, entry)).ToArray();
        var contents = new StackPanel { Spacing = 16 };
        if (rows.Length == 0)
            contents.Children.Add(PageChrome.Note("没有可用的第三方词库。"));
        foreach (var row in rows)
            contents.Children.Add(row);

        void Render()
        {
            var general = DictionaryRowState.EnabledGeneralWarning(session.Catalog.Entries,
                session.Installed?.Entries ?? Array.Empty<Fusion.Settings.Model.DictionaryEntry>());
            recommendation.Severity = general.Count > 0 ? InfoBarSeverity.Warning : InfoBarSeverity.Informational;
            recommendation.Title = general.Count > 0 ? "已启用多个通用词库：" + string.Join("、", general) : string.Empty;
            foreach (var row in rows)
                row.RenderState();
        }

        Loaded += (_, _) => { session.Changed += Render; Render(); };
        Unloaded += (_, _) => session.Changed -= Render;
        Content = DictionaryControls.Section("第三方词库", recommendation, contents);
        Render();
    }
}
