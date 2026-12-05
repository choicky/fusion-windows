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
        page.HorizontalContentAlignment = HorizontalAlignment.Stretch;
        if (page.Content is Microsoft.UI.Xaml.Controls.StackPanel column)
        {
            column.HorizontalAlignment = HorizontalAlignment.Stretch;
            column.MaxWidth = 1100;
        }
        body.Children.Add(session.CreateResultBar());
        body.Children.Add(new BaseDictionarySection(Workspace));
        body.Children.Add(new CatalogDictionarySection(session));
        body.Children.Add(new UserDictionarySection(session));
        body.Children.Add(new EnglishDictionarySection(Workspace));
        page.Loaded += async (_, _) => await session.RefreshAsync();
        return page;
    }
}
