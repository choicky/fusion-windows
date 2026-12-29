using System.Collections.Generic;

namespace Fusion.Settings.Presentation;

public static partial class PresentationMap
{
    private static PrimaryOptionPlacement[] PhrasePlacements() =>
    [
        Place(OptionDomain.Pinyin, "QuickPhraseKey", PagePhrases, PhraseQuick, 10, "快捷短语触发键"),
        Place(OptionDomain.Pinyin, "VAsQuickphrase", PagePhrases, PhraseQuick, 20, "用 v 触发"),
        Place(OptionDomain.Pinyin, "QuickPhrase", PagePhrases, PhraseQuick, 30, EditQuickPhrases,
            QuickPhraseHelp, form: OptionDisplayForm.SecondLevelPage),
        Place(OptionDomain.Pinyin, "QuickPhraseTriggerRegex", PagePhrases, Advanced, 10, "触发规则", "每行一条正则表达式。"),
        Place(OptionDomain.Pinyin, "CustomPhrase", PagePhrases, PhraseCustom, 10, EditCustomPhrases,
            CustomPhraseHelp, form: OptionDisplayForm.SecondLevelPage),
        Place(OptionDomain.Punctuation, "TypePairedPunctuationsTogether", PagePhrases, PhrasePunctuation, 5,
            "成对输入标点", "输入左引号或左括号时，自动补上右边的，光标停在中间。再打右边的符号时，会直接跳过。目前支持记事本、Word、WPS 文字、企业微信、VS Code 和福昕。"),
        Place(OptionDomain.Pinyin, "Punctuation", PagePhrases, PhrasePunctuation, 10, "标点映射", "编辑中文标点的对应关系。", form: OptionDisplayForm.SecondLevelPage),
    ];
}
