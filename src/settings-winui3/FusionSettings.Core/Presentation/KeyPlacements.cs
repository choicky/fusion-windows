using System.Collections.Generic;

namespace Fusion.Settings.Presentation;

public static partial class PresentationMap
{
    private static PresentedOptionKey AltTriggerKeys => new(OptionDomain.Global, "Hotkey/AltTriggerKeys");
    private const string ShiftPresetLabel = "使用左 Shift";
    private const string ShiftPresetDescription = "单按左 Shift，在中文和英文输入之间切换。";

    private static PrimaryOptionPlacement[] KeyPlacements() =>
    [
        Place(OptionDomain.Pinyin, "ForgetWord", PageKeys, KeysFunctions, 30, "忘记词语", "把光标放在词语上按此键，从学习记录中移除。也可在“词库 → 学过的词”中删除。"),
        Place(OptionDomain.Pinyin, "PrevPage", PageKeys, KeysPaging, 10, "上一页", null, form: OptionDisplayForm.PresetCheckbox),
        Place(OptionDomain.Pinyin, "NextPage", PageKeys, KeysPaging, 20, "下一页", null, form: OptionDisplayForm.PresetCheckbox),
        Place(OptionDomain.Pinyin, "SecondCandidate", PageKeys, KeysCandidates, 30, "选择第二个候选", null, form: OptionDisplayForm.PresetCheckbox),
        Place(OptionDomain.Pinyin, "ThirdCandidate", PageKeys, KeysCandidates, 40, "选择第三个候选", null, form: OptionDisplayForm.PresetCheckbox),
        Place(OptionDomain.Pinyin, "PrevCandidate", PageKeys, KeysCustom, 50, "上一个候选"),
        Place(OptionDomain.Pinyin, "NextCandidate", PageKeys, KeysCustom, 60, "下一个候选"),
        Place(OptionDomain.Pinyin, "CurrentCandidate", PageKeys, KeysCustom, 70, "选择当前候选"),
        Place(OptionDomain.Pinyin, "CommitRawInput", PageKeys, KeysCustom, 80, "原样上屏"),
        Place(OptionDomain.Pinyin, "ChooseCharFromPhrase", PageKeys, KeysCustom, 90, "从候选中逐字选择", "第 N 个绑定选择当前候选的第 N 个字，顺序有意义，不会被排序。"),
        Place(OptionDomain.Pinyin, "ChooseLastCharFromPhrase", PageKeys, KeysCustom, 100, "选择候选的最后一个字"),
        Place(OptionDomain.Pinyin, "BackSpaceToUnselect", PageKeys, KeysCustom, 110, "用退格取消已选的字"),
        Place(OptionDomain.Global, "Hotkey/TriggerKeys", PageKeys, KeysCustom, 125, "切换输入法"),
        Place(AltTriggerKeys.Domain, AltTriggerKeys.Name, PageKeys, KeysLanguage, 10, ShiftPresetLabel,
            ShiftPresetDescription, form: OptionDisplayForm.PresetCheckbox),
        Place(OptionDomain.Global, "Hotkey/ActivateKeys", PageKeys, KeysCustom, 130, "启用输入法"),
        Place(OptionDomain.Global, "Hotkey/DeactivateKeys", PageKeys, KeysCustom, 140, "停用输入法"),
        Place(OptionDomain.Global, "Hotkey/ConsumeRedundantActivateKeys", PageKeys, KeysCustom, 150, "忽略重复的启用或停用键"),
        Place(OptionDomain.Global, "Hotkey/EnumerateWithTriggerKeys", PageKeys, KeysCustom, 160, "按住切换键时逐个选择"),
        Place(OptionDomain.Global, "Hotkey/EnumerateForwardKeys", PageKeys, KeysCustom, 170, "切到下一个输入法"),
        Place(OptionDomain.Global, "Hotkey/EnumerateBackwardKeys", PageKeys, KeysCustom, 180, "切到上一个输入法"),
        Place(OptionDomain.Global, "Hotkey/EnumerateSkipFirst", PageKeys, KeysCustom, 190, "切换时跳过第一个"),
        Place(OptionDomain.Global, "Hotkey/EnumerateGroupForwardKeys", PageKeys, KeysCustom, 200, "切到下一组输入法"),
        Place(OptionDomain.Global, "Hotkey/EnumerateGroupBackwardKeys", PageKeys, KeysCustom, 210, "切到上一组输入法"),
        Place(OptionDomain.Global, "Hotkey/TogglePreedit", PageKeys, KeysCustom, 220, "切换文中的输入内容显示"),
        Place(OptionDomain.Global, "Hotkey/ModifierOnlyKeyTimeout", PageKeys, KeysCustom, 230, "单按修饰键的时间限制（毫秒）"),
        Place(OptionDomain.Global, "Hotkey/PrevPage", PageKeys, KeysCustom, 240, "其他候选列表上一页", "其他候选列表的翻页键。"),
        Place(OptionDomain.Global, "Hotkey/NextPage", PageKeys, KeysCustom, 250, "其他候选列表下一页", "其他候选列表的翻页键。"),
        Place(OptionDomain.Global, "Hotkey/PrevCandidate", PageKeys, KeysCustom, 260, "其他候选列表上一个候选", "其他候选列表的翻页键。"),
        Place(OptionDomain.Global, "Hotkey/NextCandidate", PageKeys, KeysCustom, 270, "其他候选列表下一个候选", "其他候选列表的翻页键。"),
    ];

    private static SecondaryOptionPlacement[] KeySecondaryPlacements() =>
    [
        new(AltTriggerKeys, new(PageKeys, KeysCustom, 120, "编辑中英文切换的完整按键列表。也可在“中英文切换”中设置。")),
        new(new(OptionDomain.Pinyin, "FilterByStroke"), new(PageKeys, KeysFunctions, 10, "也可在“辅助筛选”中设置。")),
        new(new(OptionDomain.Pinyin, "QuickPhraseKey"), new(PageKeys, KeysFunctions, 20, "也可在“短语与符号”中设置。")),
        new(new(OptionDomain.Pinyin, "PrevPage"), new(PageKeys, KeysCustom, 10, "也可在上方勾选常用组合。")),
        new(new(OptionDomain.Pinyin, "NextPage"), new(PageKeys, KeysCustom, 20, "也可在上方勾选常用组合。")),
        new(new(OptionDomain.Pinyin, "SecondCandidate"), new(PageKeys, KeysCustom, 30, "也可在上方勾选常用组合。")),
        new(new(OptionDomain.Pinyin, "ThirdCandidate"), new(PageKeys, KeysCustom, 40, "也可在上方勾选常用组合。")),
    ];
}
