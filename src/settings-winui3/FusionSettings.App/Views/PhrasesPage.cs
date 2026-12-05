using System.Linq;
using Fusion.Settings.App.Controls;
using Fusion.Settings.Presentation;
using Microsoft.UI.Xaml;

namespace Fusion.Settings.App.Views;

public sealed class PhrasesPage : SettingsPageBase
{
    private const string Entry = PresentationMap.PagePhrases;

    protected override UIElement BuildContent()
    {
        var page = PageChrome.Create("短语与符号", "自己定义的内容", out var body);
        AddGroup(body, Entry, PresentationMap.PhraseQuick);
        AddGroup(body, Entry, PresentationMap.PhraseCustom);

        var punctuation = Placements(Entry, PresentationMap.PhrasePunctuation)
            .Select(mapped => Setting(mapped, "punctuation")).OfType<SettingsRow>();
        PageChrome.AddSection(body, PresentationMap.PhrasePunctuation, null, punctuation);
        AddAdvanced(body, Entry);
        return page;
    }
}
