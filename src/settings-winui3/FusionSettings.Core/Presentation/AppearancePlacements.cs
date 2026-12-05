using System.Collections.Generic;

namespace Fusion.Settings.Presentation;

public static partial class PresentationMap
{
    private static PrimaryOptionPlacement[] AppearancePlacements() =>
    [
        Place(OptionDomain.Presentation, "CandidateLayout", PageAppearance, AppearanceWindow, 10, "排列方向", "竖排每行显示一个候选，横排把一页放在一行。自动卷轴先显示一行，翻页后展开为多行。", labels: new Dictionary<string, string> { ["Vertical"] = "竖排", ["Horizontal"] = "横排", ["AutoScroll"] = "自动卷轴" }),
        Place(OptionDomain.Pinyin, "PageSize", PageAppearance, AppearanceWindow, 20, "每页候选数"),
        Place(OptionDomain.Presentation, "FontFamily", PageAppearance, AppearanceText, 10, "字体"),
        Place(OptionDomain.Presentation, "FontSize", PageAppearance, AppearanceText, 20, "字号", "以磅为单位，不同缩放屏幕上物理大小一致。"),
    ];
}
