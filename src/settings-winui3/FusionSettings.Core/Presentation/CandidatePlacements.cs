using System;
using System.Collections.Generic;

namespace Fusion.Settings.Presentation;

public static partial class PresentationMap
{
    private static PrimaryOptionPlacement[] CandidatePlacements() =>
        new PrimaryOptionPlacement[]
        {
            new(new(OptionDomain.Pinyin, "PageSize"), new Placement(PageCandidates, "候选", 10, "每页候选数", "拼音引擎自己的每页数量，与系统默认值不同。")),
            new(new(OptionDomain.Pinyin, "Prediction"), new Placement(PageCandidates, "候选", 20, "联想")),
            new(new(OptionDomain.Pinyin, "PredictionSize"), new Placement(PageCandidates, "候选", 21, "联想候选数量")),
            new(new(OptionDomain.Pinyin, "KeepCurrentContext"), new Placement(PageCandidates, "候选", 22, "联想时保留已输入内容")),
            new(new(OptionDomain.Pinyin, "BackspaceBehaviorOnPrediction"), new Placement(PageCandidates, "候选", 23, "联想时的退格行为",
                null,
                new Dictionary<string, string>(StringComparer.Ordinal)
                {
                    // Keyed by the string the Host publishes and the profile stores, which is
                    // the engine's own display name for the value
                    // (FCITX_CONFIG_ENUM_NAME_WITH_I18N), not the C++ identifier.
                    ["Only Clear candidates"] = "仅清空候选词",
                    ["Clear candidates & backspace"] = "清空候选词并退格",
                    ["Backspace when not using on-screen keyboard"] = "不使用屏幕键盘时退格",
                })),
            new(new(OptionDomain.Pinyin, "SymbolsEnabled"), new Placement(PageCandidates, "候选", 31, "显示符号候选")),
            new(new(OptionDomain.Pinyin, "ChaiziEnabled"), new Placement(PageCandidates, "候选", 32, "显示拆字候选")),
            new(new(OptionDomain.Pinyin, "StrokeCandidateEnabled"), new Placement(PageCandidates, "候选", 33, "输入 h 时显示笔画候选")),
            new(new(OptionDomain.Pinyin, "UseKeypadAsSelection"), new Placement(PageCandidates, "候选", 40, "使用小键盘选择候选")),
            new(new(OptionDomain.Pinyin, "MixedAutoSpacing"), new Placement(PageCandidates, "英文候选与混输", 20, "混输候选自动加空格",
                "只作用于候选本身：一条候选同时含中文段和英文段时，在中文与英文的分界处插一个空格，"
                + "上屏的整串文字随之带空格。纯中文或纯英文的候选只有一个来源段，不受影响；"
                + "文档里已经写好的文字也不会被改动。默认关闭。")),
            new(new(OptionDomain.Pinyin, "AuxiliaryFilter"), new Placement(PageCandidates, "辅助筛选", 10, "辅助筛选方式",
                "输入拼音或双拼、候选栏出现后，按下「辅助筛选触发键」进入筛选，再输入辅助码收窄候选："
                + "笔画按字的笔顺输入，墨奇按两位字母码输入。触发键在「按键 › 辅助筛选」中设置，"
                + "选「关闭」时它不起作用。",
                new Dictionary<string, string>(StringComparer.Ordinal)
                {
                    ["Disabled"] = "关闭",
                    ["Stroke"] = "笔画",
                    ["MoQi"] = "墨奇",
                })),
            new(new(OptionDomain.Pinyin, "PreeditMode"), new Placement(PageCandidates, "预编辑", 10, "预编辑模式",
                null,
                new Dictionary<string, string>(StringComparer.Ordinal)
                {
                    ["Do not show"] = "不显示",
                    ["Composing pinyin"] = "显示拼音串",
                    ["Commit preview"] = "显示提交预览",
                })),
            new(new(OptionDomain.Pinyin, "PinyinInPreedit"), new Placement(PageCandidates, "预编辑", 20, "在预编辑中显示完整拼音")),
            new(new(OptionDomain.Pinyin, "PreeditCursorPositionAtBeginning"), new Placement(PageCandidates, "预编辑", 30, "光标固定在预编辑开头")),
            new(new(OptionDomain.Pinyin, "Learning"), new Placement(PageCandidates, "学习", 10, "启用学习")),
            new(new(OptionDomain.Pinyin, "SwitchInputMethodBehavior"), new Placement(PageCandidates, "更多设置", 10, "切换输入法时的处理",
                null,
                new Dictionary<string, string>(StringComparer.Ordinal)
                {
                    ["Clear"] = "清空",
                    ["Commit current preedit"] = "提交当前预编辑",
                    ["Commit default selection"] = "提交默认选择",
                })),
            new(new(OptionDomain.Pinyin, "Number of sentence"), new Placement(PageCandidates, "更多设置", 20, "联想句子数量")),
            new(new(OptionDomain.Pinyin, "WordCandidateLimit"), new Placement(PageCandidates, "更多设置", 30, "词组候选数量")),
            new(new(OptionDomain.Pinyin, "LongWordLengthLimit"), new Placement(PageCandidates, "更多设置", 40, "长词提示长度")),
            new(new(OptionDomain.Pinyin, "ShuangpinProfile"), new Placement(PageCandidates, "双拼", 10, "双拼方案",
                null,
                new Dictionary<string, string>(StringComparer.Ordinal)
                {
                    ["Ziranma"] = "自然码",
                    ["MS"] = "微软",
                    ["Ziguang"] = "紫光",
                    ["ABC"] = "智能ABC",
                    ["Zhongwenzhixing"] = "中文之星",
                    ["PinyinJiajia"] = "拼音加加",
                    ["Xiaohe"] = "小鹤",
                    ["GB"] = "国标",
                    ["Custom"] = "自定义",
                })),
            new(new(OptionDomain.Pinyin, "ShowShuangpinMode"), new Placement(PageCandidates, "双拼", 20, "显示双拼提示")),
            new(new(OptionDomain.Fuzzy, "Correction"), new Placement(PageCandidates, "模糊音", 900, "纠错布局",
                null,
                new Dictionary<string, string>(StringComparer.Ordinal)
                {
                    ["None"] = "无",
                    ["QWERTY"] = "QWERTY",
                })),
            new(new(OptionDomain.Global, "Behavior/ActiveByDefault"), new Placement(PageCandidates, "系统输入行为", 10, "默认启用输入法")),
            new(new(OptionDomain.Global, "Behavior/resetStateWhenFocusIn"), new Placement(PageCandidates, "系统输入行为", 20, "获得焦点时重置状态",
                null,
                PropagatePolicy())),
            new(new(OptionDomain.Global, "Behavior/ShareInputState"), new Placement(PageCandidates, "系统输入行为", 30, "共享输入状态",
                null,
                PropagatePolicy())),
            new(new(OptionDomain.Global, "Behavior/PreeditEnabledByDefault"), new Placement(PageCandidates, "系统输入行为", 40, "在应用中显示预编辑")),
            new(new(OptionDomain.Global, "Behavior/DefaultPageSize"), new Placement(PageCandidates, "系统输入行为", 50, "系统默认每页候选数",
                "这是系统的默认值，拼音页有自己的每页候选数，两者不同。")),
            new(new(OptionDomain.Global, "Behavior/AutoSavePeriod"), new Placement(PageCandidates, "系统输入行为", 60, "自动保存间隔（分钟）")),
            new(new(OptionDomain.Global, "Behavior/AllowInputMethodForPassword"), new Placement(PageCandidates, "系统输入行为", 70, "允许在密码框中使用输入法")),
            new(new(OptionDomain.Global, "Behavior/ShowPreeditForPassword"), new Placement(PageCandidates, "系统输入行为", 80, "在密码框中显示预编辑")),
            new(new(OptionDomain.Global, "Behavior/ShowInputMethodInformation"), new Placement(PageCandidates, "系统输入行为", 90, "切换时显示输入法提示",
                "提示由 notifications 组件提供，本安装包未包含该组件，因此此项不会产生可见效果。")),
            new(new(OptionDomain.Global, "Behavior/showInputMethodInformationWhenFocusIn"), new Placement(PageCandidates, "系统输入行为", 100, "获得焦点时显示提示",
                "提示由 notifications 组件提供，本安装包未包含该组件。")),
            new(new(OptionDomain.Global, "Behavior/CompactInputMethodInformation"), new Placement(PageCandidates, "系统输入行为", 110, "显示紧凑提示",
                "提示由 notifications 组件提供，本安装包未包含该组件。")),
            new(new(OptionDomain.Global, "Behavior/ShowFirstInputMethodInformation"), new Placement(PageCandidates, "系统输入行为", 120, "显示第一个输入法的提示",
                "提示由 notifications 组件提供，本安装包未包含该组件。")),
            new(new(OptionDomain.Presentation, "CandidateLayout"), new Placement(PageCandidates, "候选窗口", 10, "候选排列方向",
                "竖排每个候选占一行；横排把这一页的候选排在同一行；自动卷轴先显示一行，"
                + "按过第一个“下一页”后展开成多行，每行候选数取输入法自己的每页候选数（最多五行，"
                + "屏幕放不下时少显示几行），“下一页”先下移一行并保持所在列，到底再进入下一屏。"
                + "若输入法为某个候选列表指定了排列方向"
                + "（例如快捷短语、Unicode 等模式），输入法的指定优先于这里的设置。",
                new Dictionary<string, string>(StringComparer.Ordinal)
                {
                    ["Vertical"] = "竖排",
                    ["Horizontal"] = "横排",
                    ["AutoScroll"] = "自动卷轴",
                })),
            new(new(OptionDomain.Presentation, "FontFamily"), new Placement(PageCandidates, "候选窗口", 20, "候选字体",
                "候选窗口中候选文字使用的字体。字体不存在时由 Windows 自动替换为相近字体，"
                + "缺少的字由系统字体链接补齐。")),
            new(new(OptionDomain.Presentation, "FontSize"), new Placement(PageCandidates, "候选窗口", 30, "字号（磅）",
                "候选文字的字号，以磅为单位，所以在不同缩放比例的屏幕上保持相同的物理大小。"
                + "不是按屏幕缩小字号来迁就越界。")),
        };
}
