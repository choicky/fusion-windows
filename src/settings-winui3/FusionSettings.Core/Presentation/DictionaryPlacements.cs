namespace Fusion.Settings.Presentation;

public static partial class PresentationMap
{
    private static PrimaryOptionPlacement[] DictionaryPlacements() =>
        new PrimaryOptionPlacement[]
        {
            new(new(OptionDomain.Pinyin, "ExtBEnabled"), new Placement(PageDictionaries, "基础词库", 10, "CJK 扩展 B 词库")),
            new(new(OptionDomain.Pinyin, "SpellEnabled"), new Placement(PageDictionaries, "中英混合输入", 10, "英文词汇 / Fusion 英文基础词库",
                "英文候选的唯一开关。打开时，英文词可以作为一个候选和中文候选一起出现，"
                + "也可以和拼音拼成一条中英混输的候选；关闭后拼音与双拼只给中文候选。"
                + "没有另外的「启用混输」开关。")),
        };
}
