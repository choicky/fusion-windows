using System;
using System.Collections.Generic;

namespace Fusion.Settings.Presentation;

public static partial class PresentationMap
{
    private static PrimaryOptionPlacement[] KeyPlacements() =>
        new PrimaryOptionPlacement[]
        {
            new(new(OptionDomain.Pinyin, "ForgetWord"), new Placement(PageKeys, "学习", 10, "忘记词语",
                "把光标放在词语上按下此键，可以把它从学习记录中移除。")),
            new(new(OptionDomain.Pinyin, "PrevPage"), new Placement(PageKeys, "翻页", 10, "上一页")),
            new(new(OptionDomain.Pinyin, "NextPage"), new Placement(PageKeys, "翻页", 20, "下一页")),
            new(new(OptionDomain.Pinyin, "PrevCandidate"), new Placement(PageKeys, "候选导航", 10, "上一个候选")),
            new(new(OptionDomain.Pinyin, "NextCandidate"), new Placement(PageKeys, "候选导航", 20, "下一个候选")),
            new(new(OptionDomain.Pinyin, "CurrentCandidate"), new Placement(PageKeys, "候选导航", 30, "选择当前候选")),
            new(new(OptionDomain.Pinyin, "SecondCandidate"), new Placement(PageKeys, "候选选择", 10, "选择第二个候选")),
            new(new(OptionDomain.Pinyin, "ThirdCandidate"), new Placement(PageKeys, "候选选择", 20, "选择第三个候选")),
            new(new(OptionDomain.Pinyin, "CommitRawInput"), new Placement(PageKeys, "上屏", 10, "直接上屏原始输入",
                "在此路径上，带 Ctrl/Alt/Shift 的组合键与 KP_Enter 不会被送达引擎，只有未修饰的按键生效。")),
            new(new(OptionDomain.Pinyin, "ChooseCharFromPhrase"), new Placement(PageKeys, "短语选字", 10, "从候选中逐字选择",
                "第 N 个绑定选择当前候选的第 N 个字，顺序有意义，不会被排序。")),
            new(new(OptionDomain.Pinyin, "ChooseLastCharFromPhrase"), new Placement(PageKeys, "短语选字", 20, "选择候选的最后一个字")),
            new(new(OptionDomain.Pinyin, "BackSpaceToUnselect"), new Placement(PageKeys, "短语选字", 30, "用退格取消已选的字")),
            new(new(OptionDomain.Pinyin, "QuickPhraseKey"), new Placement(PageKeys, "快捷短语", 10, "触发键")),
            new(new(OptionDomain.Pinyin, "VAsQuickphrase"), new Placement(PageKeys, "快捷短语", 20, "用 v 触发快捷短语")),
            new(new(OptionDomain.Pinyin, "FilterByStroke"), new Placement(PageKeys, "辅助筛选", 10, "辅助筛选触发键",
                "候选栏出现后按下这组按键进入辅助筛选。筛选方式在「候选与输入 › 辅助筛选」中设置；"
                + "选「关闭」时这组按键不起作用。")),
            new(new(OptionDomain.Pinyin, "QuickPhraseTriggerRegex"), new Placement(PageKeys, "更多设置", 20, "触发快捷短语的规则",
                "每行一条正则表达式。")),
            new(new(OptionDomain.Global, "Hotkey/TriggerKeys"), new Placement(PageKeys, "系统快捷键", 10, "切换输入法")),
            new(new(OptionDomain.Global, "Hotkey/AltTriggerKeys"), new Placement(PageKeys, "系统快捷键", 20, "临时切换输入法")),
            new(new(OptionDomain.Global, "Hotkey/ActivateKeys"), new Placement(PageKeys, "系统快捷键", 30, "启用输入法")),
            new(new(OptionDomain.Global, "Hotkey/DeactivateKeys"), new Placement(PageKeys, "系统快捷键", 40, "停用输入法")),
            new(new(OptionDomain.Global, "Hotkey/ConsumeRedundantActivateKeys"), new Placement(PageKeys, "系统快捷键", 50, "忽略重复的启用/停用键")),
            new(new(OptionDomain.Global, "Hotkey/EnumerateWithTriggerKeys"), new Placement(PageKeys, "系统快捷键", 60, "按住切换键时枚举")),
            new(new(OptionDomain.Global, "Hotkey/EnumerateForwardKeys"), new Placement(PageKeys, "系统快捷键", 70, "向前枚举输入法")),
            new(new(OptionDomain.Global, "Hotkey/EnumerateBackwardKeys"), new Placement(PageKeys, "系统快捷键", 80, "向后枚举输入法")),
            new(new(OptionDomain.Global, "Hotkey/EnumerateSkipFirst"), new Placement(PageKeys, "系统快捷键", 90, "枚举时跳过第一个")),
            new(new(OptionDomain.Global, "Hotkey/EnumerateGroupForwardKeys"), new Placement(PageKeys, "系统快捷键", 100, "向前切换输入法组")),
            new(new(OptionDomain.Global, "Hotkey/EnumerateGroupBackwardKeys"), new Placement(PageKeys, "系统快捷键", 110, "向后切换输入法组")),
            new(new(OptionDomain.Global, "Hotkey/TogglePreedit"), new Placement(PageKeys, "系统快捷键", 120, "切换内嵌预编辑")),
            new(new(OptionDomain.Global, "Hotkey/ModifierOnlyKeyTimeout"), new Placement(PageKeys, "系统快捷键", 130, "修饰键触发时限（毫秒）")),
            new(new(OptionDomain.Global, "Hotkey/PrevPage"), new Placement(PageKeys, "系统回退翻页", 10, "上一页（回退）",
                "这一组与拼音引擎的翻页键是两个不同的选项：它由核心的回退路径使用，不是拼音候选列表的翻页键。")),
            new(new(OptionDomain.Global, "Hotkey/NextPage"), new Placement(PageKeys, "系统回退翻页", 20, "下一页（回退）",
                "这一组与拼音引擎的翻页键是两个不同的选项：它由核心的回退路径使用，不是拼音候选列表的翻页键。")),
            new(new(OptionDomain.Global, "Hotkey/PrevCandidate"), new Placement(PageKeys, "系统回退翻页", 30, "上一个候选（回退）")),
            new(new(OptionDomain.Global, "Hotkey/NextCandidate"), new Placement(PageKeys, "系统回退翻页", 40, "下一个候选（回退）")),
        };
}
