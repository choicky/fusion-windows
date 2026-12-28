using System.Collections.Generic;
using System.Threading.Tasks;
using System.Linq;
using Fusion.Settings.Dictionaries;
using Fusion.Settings.App.Controls;
using Microsoft.UI.Xaml.Controls;
using Fusion.Settings.Presentation;
using Fusion.Settings.App.Services;
using Microsoft.UI.Xaml;

namespace Fusion.Settings.App.Views;

public sealed class DictionariesPage : SettingsPageBase
{
    internal const string DownloadTag = "downloads";
    private readonly DictionaryPageSession session;
    private readonly bool downloads;

    internal DictionariesPage(DictionaryPageSession session, bool downloads)
    {
        this.session = session;
        this.downloads = downloads;
    }

    protected override bool CanRefresh => Content is null || !session.Busy;

    internal Task ReloadDictionariesAsync() => session.RefreshAsync(reload: true);

    protected override UIElement BuildContent()
    {
        var page = PageChrome.Create(downloads ? "下载词库" : "词库",
            downloads ? "选择要下载的通用词库和专有名词词库。" : "用哪些词、怎么学", out var body, maximumWidth: 1100);
        body.Children.Add(session.CreateResultBar());
        page.Loaded += async (_, _) => await session.RefreshAsync();
        if (downloads)
        {
            body.Children.Add(new CatalogDictionarySection(session));
            return page;
        }

        const string entry = PresentationMap.PageDictionaries;
        var words = Link(PresentationMap.LearnedWords, "查看、修改或导出输入法学过的中文词。", "管理…",
            LearnedWordsPage.PageTag);
        PageChrome.AddSection(body, PresentationMap.DictionaryLearning, null,
            Rows(entry, PresentationMap.DictionaryLearning).Prepend(words));
        var installed = new StackPanel { Spacing = 8 };
        installed.Children.Add(new SettingsRow { Header = "简体中文基础词库", Secondary = "内置", Actions = new TextBlock { Text = "必需" } });
        foreach (var row in Rows(entry, PresentationMap.DictionaryInstalled))
            installed.Children.Add(new EnglishDictionarySection(row));
        body.Children.Add(new UserDictionarySection(session, installed));
        var more = new StackPanel { Spacing = 8 };
        more.Children.Add(Link("下载词库", "浏览通用词库和专有名词词库。", "查看…", DownloadTag));
        more.Children.Add(new TransferRows(session));
        body.Children.Add(DictionaryControls.Section("更多词库", more));
        AddAdvanced(body, entry);
        return page;
    }
}

internal sealed class TransferRows : StackPanel
{
    public TransferRows(DictionaryPageSession session)
    {
        Spacing = 8;
        var rows = new Dictionary<DictionaryCatalogEntry, CatalogDictionaryRow>();
        void Render()
        {
            // RunAsync announces Busy before invoking the clicked row. Keep its XamlRoot attached.
            int index = 0;
            foreach (var entry in session.Catalog.Entries)
            {
                if (DictionaryRowState.ShowInMore(session.FindInstalled(entry), session.TransferFor(entry)))
                {
                    if (!rows.ContainsKey(entry))
                    {
                        var row = new CatalogDictionaryRow(session, entry);
                        rows.Add(entry, row);
                        Children.Insert(index, row);
                    }
                    index++;
                }
                else if (rows.Remove(entry, out var removed))
                {
                    Children.Remove(removed);
                }
            }
            Visibility = Children.Count == 0 ? Visibility.Collapsed : Visibility.Visible;
        }
        Loaded += (_, _) => { session.Changed += Render; Render(); };
        Unloaded += (_, _) => session.Changed -= Render;
    }
}
