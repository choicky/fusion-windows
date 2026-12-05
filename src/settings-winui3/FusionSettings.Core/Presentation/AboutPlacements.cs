using System.Collections.Generic;
using System.Linq;

namespace Fusion.Settings.Presentation;

public sealed record UnsupportedSetting(string Name, string Reason, PresentedOptionKey? Key = null);

public static partial class PresentationMap
{
    private const string NotificationsUnavailable = "安装包未包含输入法提示组件。";

    public static IReadOnlyList<UnsupportedSetting> Unsupported { get; } =
    [
        new("切换时显示输入法提示", NotificationsUnavailable, new(OptionDomain.Global, "Behavior/ShowInputMethodInformation")),
        new("获得焦点时显示提示", NotificationsUnavailable, new(OptionDomain.Global, "Behavior/showInputMethodInformationWhenFocusIn")),
        new("显示紧凑提示", NotificationsUnavailable, new(OptionDomain.Global, "Behavior/CompactInputMethodInformation")),
        new("显示第一个输入法的提示", NotificationsUnavailable, new(OptionDomain.Global, "Behavior/ShowFirstInputMethodInformation")),
        new("简繁转换", "安装包未包含简繁转换组件（chttrans）。", new(OptionDomain.Pinyin, "Chttrans")),
        new("云拼音", "安装包未包含云拼音组件。"),
        new("搜狗 .scel 导入", "安装包未包含搜狗词库转换工具。"),
        new("带修饰键的快捷键与纯修饰键", "Windows TSF 输入路径不支持 Ctrl/Alt/Win 组合及部分单按修饰键。单按 Shift 仍可用。"),
        new("快捷短语编辑器", "Windows 编辑器尚未提供。"),
        new("自定义短语编辑器", "Windows 编辑器尚未提供。"),
    ];

    private static bool IsUnsupported(PresentedOptionKey key) => Unsupported.Any(option => option.Key == key);
}
