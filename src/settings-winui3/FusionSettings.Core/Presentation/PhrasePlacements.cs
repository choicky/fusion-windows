using System.Collections.Generic;

namespace Fusion.Settings.Presentation;

public static partial class PresentationMap
{
    private static PrimaryOptionPlacement[] PhrasePlacements() =>
    [
        Place(OptionDomain.Pinyin, "QuickPhraseKey", PagePhrases, PhraseQuick, 10, "快捷短语触发键"),
        Place(OptionDomain.Pinyin, "VAsQuickphrase", PagePhrases, PhraseQuick, 20, "用 v 触发"),
        Place(OptionDomain.Pinyin, "QuickPhrase", PagePhrases, PhraseQuick, 30, "编辑快捷短语", "Windows 编辑器尚未提供。", form: OptionDisplayForm.StatusOnly),
        Place(OptionDomain.Pinyin, "QuickPhraseTriggerRegex", PagePhrases, Advanced, 10, "触发规则", "每行一条正则表达式。"),
        Place(OptionDomain.Pinyin, "CustomPhrase", PagePhrases, PhraseCustom, 10, EditCustomPhrases,
            CustomPhraseHelp, form: OptionDisplayForm.SecondLevelPage),
        Place(OptionDomain.Pinyin, "Punctuation", PagePhrases, PhrasePunctuation, 10, "标点映射", "编辑中文标点的对应关系。", form: OptionDisplayForm.SecondLevelPage),
    ];
}
