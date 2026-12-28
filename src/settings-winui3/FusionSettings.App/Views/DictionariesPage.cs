using System.Threading.Tasks;
using System.Linq;
using Fusion.Settings.App.Controls;
using Microsoft.UI.Xaml.Controls;
using Fusion.Settings.Presentation;
using Fusion.Settings.App.Services;
using Microsoft.UI.Xaml;

namespace Fusion.Settings.App.Views;

public sealed class DictionariesPage : SettingsPageBase
{
    private DictionaryPageSession? session;

    protected override bool CanRefresh => session?.Busy != true;

    internal Task ReloadDictionariesAsync() =>
        session?.RefreshAsync(reload: true) ?? Task.CompletedTask;

    protected override UIElement BuildContent()
    {
        session ??= new DictionaryPageSession(Workspace.Endpoint, message =>
        {
            // A download may finish after navigation. Keep its result on its own page.
            if (IsLoaded && !Workspace.IsBusy)
                Workspace.Report(message, dictionaryResult: true);
        });
        var page = PageChrome.Create("词库", "用哪些词、怎么学", out var body, maximumWidth: 1100);
        body.Children.Add(session.CreateResultBar());
        const string entry = PresentationMap.PageDictionaries;
        var words = Link(PresentationMap.LearnedWords, "查看、修改或导出输入法学过的中文词。", "管理…",
            LearnedWordsPage.PageTag);
        PageChrome.AddSection(body, PresentationMap.DictionaryLearning, null,
            Rows(entry, PresentationMap.DictionaryLearning).Prepend(words));
        var installed = new StackPanel { Spacing = 8 };
        installed.Children.Add(new SettingsRow { Header = "简体中文基础词库", Actions = new TextBlock { Text = "必需" } });
        foreach (var row in Rows(entry, PresentationMap.DictionaryInstalled))
            installed.Children.Add(new EnglishDictionarySection(row));
        body.Children.Add(new UserDictionarySection(session, installed));
        body.Children.Add(new CatalogDictionarySection(session));
        AddAdvanced(body, entry);
        page.Loaded += async (_, _) => await session.RefreshAsync();
        return page;
    }
}
