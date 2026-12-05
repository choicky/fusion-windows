using System.Collections.Generic;

namespace Fusion.Settings.Presentation;

public static partial class PresentationMap
{
    private static PrimaryOptionPlacement[] MixedPlacements() =>
    [
        Place(OptionDomain.Pinyin, "SpellEnabled", PageMixed, MixedGroup, 10, "英文词汇", "打开后，英文单词会出现在候选中，也能和拼音组成中英混合的词。"),
        Place(OptionDomain.Pinyin, "MixedAutoSpacing", PageMixed, MixedGroup, 20, "中文与英文之间自动加空格", "只作用于中英混合的候选。默认关闭。"),
    ];
}
