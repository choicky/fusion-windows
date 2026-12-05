using System.Collections.Generic;

namespace Fusion.Settings.Presentation;

public static partial class PresentationMap
{
    private static PrimaryOptionPlacement[] AuxiliaryPlacements() =>
    [
        Place(OptionDomain.Pinyin, "AuxiliaryFilter", PageAuxiliary, AuxiliaryGroup, 10, "筛选方式", null, labels: new Dictionary<string, string> { ["Disabled"] = "关闭", ["Stroke"] = "笔画", ["MoQi"] = "墨奇" }),
        Place(OptionDomain.Pinyin, "FilterByStroke", PageAuxiliary, AuxiliaryGroup, 20, "辅助筛选触发键", null, dependency: new(new(OptionDomain.Pinyin, "AuxiliaryFilter"), "Disabled", "选择筛选方式后可用")),
    ];
}
