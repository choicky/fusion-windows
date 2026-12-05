using System.Collections.Generic;

namespace Fusion.Settings.Presentation;

public static partial class PresentationMap
{
    public const string DictionaryPendingInstall = "已下载，等待安装";
    public const string DictionaryRetryInstall = "重试安装";

    private static PrimaryOptionPlacement[] DictionaryPlacements() =>
    [
        Place(OptionDomain.Pinyin, "ExtBEnabled", PageDictionaries, DictionaryBase, 10, "CJK 扩展 B 词库", "收录不常用的生僻字（扩展 B 区及以后）。一般无需开启。"),
        Place(OptionDomain.Pinyin, "DictManager", PageDictionaries, DictionaryBase, 20, "词库管理", null, form: OptionDisplayForm.SecondLevelPage),
        Place(OptionDomain.Pinyin, "Learning", PageDictionaries, DictionaryLearning, 10, "启用学习", "根据你的选择调整候选顺序。"),
        Place(OptionDomain.Global, "Behavior/AutoSavePeriod", PageDictionaries, DictionaryLearning, 20, "自动保存间隔（分钟）"),
        Place(OptionDomain.Pinyin, "ForgetWord", PageDictionaries, DictionaryLearning, 30, "忘记词语", "把光标放在词语上按此键，从学习记录中移除。"),
    ];

    private static SecondaryOptionPlacement[] DictionarySecondaryPlacements() =>
    [
        new(new(OptionDomain.Pinyin, "SpellEnabled"), new(PageDictionaries, DictionaryEnglish, 10,
            "也可在“中英混输”中设置。")),
    ];
}
