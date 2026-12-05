using System.Linq;
using System.Threading.Tasks;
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
        session ??= new DictionaryPageSession(Workspace.Endpoint);
        var page = PageChrome.Create("词库管理", "管理拼音与双拼共用的词库。", out var body);
        var options = PinyinRows(Workspace, PresentationMap.PageDictionaries).ToArray();
        body.Children.Add(session.CreateResultBar());
        body.Children.Add(new BaseDictionarySection(options.Where(row => row.Section == "基础词库")
            .Select(row => row.Row)));
        body.Children.Add(new CatalogDictionarySection(session));
        body.Children.Add(new UserDictionarySection(session));
        body.Children.Add(new EnglishDictionarySection(options.Where(row => row.Section == "中英混合输入")
            .Select(row => row.Row)));
        page.Loaded += async (_, _) => await session.RefreshAsync();
        return page;
    }
}
