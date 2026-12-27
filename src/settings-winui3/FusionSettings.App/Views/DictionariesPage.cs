using System.Threading.Tasks;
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
        body.Children.Add(new BaseDictionarySection(PresentationMap.DictionaryBase,
            Rows(entry, PresentationMap.DictionaryBase)));
        body.Children.Add(new CatalogDictionarySection(session));
        body.Children.Add(new UserDictionarySection(session));
        body.Children.Add(Link(PresentationMap.LearnedWords, "查看、修改或导出输入法学过的中文词。", "管理…",
            LearnedWordsPage.PageTag));
        foreach (var row in Rows(entry, PresentationMap.DictionaryEnglish))
            body.Children.Add(new EnglishDictionarySection(PresentationMap.DictionaryEnglish, row));
        AddGroup(body, entry, PresentationMap.DictionaryLearning);
        AddAdvanced(body, entry);
        page.Loaded += async (_, _) => await session.RefreshAsync();
        return page;
    }
}
