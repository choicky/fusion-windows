using System.Collections.Generic;
using System.Linq;

namespace Fusion.Settings.Presentation;

public static partial class PresentationMap
{
    public const string Traditional = "输出繁体中文";
    public const string Standard = "繁体标准";
    public const string OutputUnavailable = "无法使用繁体转换，请检查安装包中的转换数据。";
    public const string OutputConflict = "繁体设置已在别处修改。草稿已保留，请重新加载。";
    public const string ReloadOutput = "重新加载繁体设置（放弃本项修改）";

    private static PrimaryOptionPlacement[] InputPlacements() =>
    [
        Place(OptionDomain.Pinyin, "ShuangpinProfile", PageInput, InputMethods, 10, "双拼方案", "自然码、小鹤、微软等。", labels: new Dictionary<string, string> { ["Ziranma"] = "自然码", ["MS"] = "微软", ["Ziguang"] = "紫光", ["ABC"] = "智能ABC", ["Zhongwenzhixing"] = "中文之星", ["PinyinJiajia"] = "拼音加加", ["Xiaohe"] = "小鹤", ["GB"] = "国标", ["Custom"] = "自定义" }),
        Place(OptionDomain.Pinyin, "ShowShuangpinMode", PageInput, InputMethods, 20, "显示双拼提示", "在候选中提示双拼对应的全拼。"),
        Place(OptionDomain.Pinyin, "Chttrans", PageInput, InputMethods, 30, Traditional, null),
        Place(OptionDomain.Pinyin, "Prediction", PageInput, InputCandidates, 20, "联想", "上屏后根据刚输入的词推荐下一个词。"),
        Place(OptionDomain.Pinyin, "PredictionSize", PageInput, InputCandidates, 30, "联想候选数量", null, dependency: PredictionOff()),
        Place(OptionDomain.Pinyin, "KeepCurrentContext", PageInput, InputCandidates, 40, "联想时保留已输入内容", null, dependency: PredictionOff()),
        Place(OptionDomain.Pinyin, "BackspaceBehaviorOnPrediction", PageInput, InputCandidates, 50, "联想时按退格", null, labels: new Dictionary<string, string> { ["Only Clear candidates"] = "仅清空候选词", ["Clear candidates & backspace"] = "清空候选词并退格", ["Backspace when not using on-screen keyboard"] = "不使用屏幕键盘时退格" }, dependency: PredictionOff()),
        Place(OptionDomain.Pinyin, "SymbolsEnabled", PageInput, InputCandidates, 60, "显示符号候选", "输入特定拼音时给出相应符号。"),
        Place(OptionDomain.Pinyin, "ChaiziEnabled", PageInput, InputCandidates, 70, "显示拆字候选", "用部件拼音找生僻字。"),
        Place(OptionDomain.Pinyin, "StrokeCandidateEnabled", PageInput, InputCandidates, 80, "输入 h 时显示笔画候选", "不会读的字可用笔画输入。"),
        Place(OptionDomain.Fuzzy, "Correction", PageInput, FuzzyOptions, 10, "纠错布局", "按键盘相邻键容忍打错。", labels: new Dictionary<string, string> { ["None"] = "无", ["QWERTY"] = "标准键盘布局（QWERTY）" }),
        Place(OptionDomain.Fuzzy, "AN_ANG", PageInput, FuzzyOptions, 20, "an 与 ang"),
        Place(OptionDomain.Fuzzy, "C_CH", PageInput, FuzzyOptions, 21, "c 与 ch"),
        Place(OptionDomain.Fuzzy, "EN_ENG", PageInput, FuzzyOptions, 22, "en 与 eng"),
        Place(OptionDomain.Fuzzy, "F_H", PageInput, FuzzyOptions, 23, "f 与 h"),
        Place(OptionDomain.Fuzzy, "IAN_IANG", PageInput, FuzzyOptions, 24, "ian 与 iang"),
        Place(OptionDomain.Fuzzy, "IN_ING", PageInput, FuzzyOptions, 25, "in 与 ing"),
        Place(OptionDomain.Fuzzy, "Inner", PageInput, FuzzyOptions, 26, "拼音内切分（xian → xi'an）"),
        Place(OptionDomain.Fuzzy, "InnerShort", PageInput, FuzzyOptions, 27, "短拼音内切分（qie → qi'e）"),
        Place(OptionDomain.Fuzzy, "L_N", PageInput, FuzzyOptions, 28, "l 与 n"),
        Place(OptionDomain.Fuzzy, "L_R", PageInput, FuzzyOptions, 29, "l 与 r"),
        Place(OptionDomain.Fuzzy, "LowerCaseMatchLetter", PageInput, FuzzyOptions, 30, "小写时匹配字母"),
        Place(OptionDomain.Fuzzy, "NG_GN", PageInput, FuzzyOptions, 31, "常见错误纠正"),
        Place(OptionDomain.Fuzzy, "PartialFinal", PageInput, FuzzyOptions, 32, "韵母部分匹配（e → en、eng、ei）"),
        Place(OptionDomain.Fuzzy, "PartialSp", PageInput, FuzzyOptions, 33, "输入长度大于 4 时进行部分双拼匹配"),
        Place(OptionDomain.Fuzzy, "S_SH", PageInput, FuzzyOptions, 34, "s 与 sh"),
        Place(OptionDomain.Fuzzy, "UAN_UANG", PageInput, FuzzyOptions, 35, "uan 与 uang"),
        Place(OptionDomain.Fuzzy, "U_OU", PageInput, FuzzyOptions, 36, "u 与 ou"),
        Place(OptionDomain.Fuzzy, "VE_UE", PageInput, FuzzyOptions, 37, "将 ue 匹配为 ve"),
        Place(OptionDomain.Fuzzy, "V_U", PageInput, FuzzyOptions, 38, "u 与 v"),
        Place(OptionDomain.Fuzzy, "Z_ZH", PageInput, FuzzyOptions, 39, "z 与 zh"),
        Place(OptionDomain.Global, "Behavior/ActiveByDefault", PageInput, InputState, 10, "默认状态", "新打开的窗口先用哪种状态。", labels: new Dictionary<string, string> { ["True"] = Chinese, ["False"] = English }),
        Place(OptionDomain.Pinyin, "SwitchInputMethodBehavior", PageInput, InputPreedit, 50, "切换输入法时未上屏的内容", null, labels: new Dictionary<string, string> { ["Clear"] = "清空", ["Commit current preedit"] = "上屏拼音串", ["Commit default selection"] = "上屏首选" }),
        Place(OptionDomain.Pinyin, "PreeditMode", PageInput, InputPreedit, 10, "在文中显示正在输入的内容", null, labels: new Dictionary<string, string> { ["Do not show"] = "不显示", ["Composing pinyin"] = "显示拼音", ["Commit preview"] = "显示将要上屏的文字" }),
        Place(OptionDomain.Pinyin, "PinyinInPreedit", PageInput, InputPreedit, 20, "显示完整拼音", "在拼音串中显示能还原的完整拼音，例如把双拼编码展开成全拼。"),
        Place(OptionDomain.Pinyin, "PreeditCursorPositionAtBeginning", PageInput, InputPreedit, 30, "光标停在开头", "在文中显示拼音或上屏预览时，光标停在这段内容的开头。"),
        Place(OptionDomain.Global, "Behavior/PreeditEnabledByDefault", PageInput, InputPreedit, 40, "默认在应用中显示", "默认允许在应用的输入位置显示尚未上屏的内容。"),
        Place(OptionDomain.Pinyin, "WordCandidateLimit", PageInput, Advanced, 10, "词组候选数量"),
        Place(OptionDomain.Pinyin, "LongWordLengthLimit", PageInput, Advanced, 20, "长词提示长度"),
        Place(OptionDomain.Pinyin, "Number of sentence", PageInput, Advanced, 30, "整句候选数量"),
        Place(OptionDomain.Pinyin, "UseKeypadAsSelection", PageInput, Advanced, 40, "用小键盘数字选候选"),
        Place(OptionDomain.Global, "Behavior/DefaultPageSize", PageInput, Advanced, 50, "其他候选列表每页数量", "用于快捷短语等其他列表；拼音候选以“每页候选数”为准。"),
        Place(OptionDomain.Global, "Behavior/AllowInputMethodForPassword", PageInput, Advanced, 60, "允许在密码框中使用输入法"),
        Place(OptionDomain.Global, "Behavior/ShowPreeditForPassword", PageInput, Advanced, 70, "在密码框中显示正在输入的内容", null, dependency: new(new(OptionDomain.Global, "Behavior/AllowInputMethodForPassword"), "False", "允许在密码框中使用输入法后可用")),
        Place(OptionDomain.Global, "Behavior/resetStateWhenFocusIn", PageInput, Applications, 10, "没有列出的应用，切回来时", null,
            labels: new Dictionary<string, string> { ["No"] = "保持离开时的状态", ["Program"] = "恢复默认状态", ["All"] = "恢复默认状态（旧值）" },
            dependency: new(new(OptionDomain.Global, "Behavior/ShareInputState"), "All", AllShared)),
        Place(OptionDomain.Global, "Behavior/ShareInputState", PageInput, InputState, 20, "切换状态时影响", null,
            labels: new Dictionary<string, string> { ["No"] = "只影响当前窗口", ["Program"] = "同一应用的所有窗口", ["All"] = "所有应用" }),
    ];

    private static SecondaryOptionPlacement[] InputSecondaryPlacements() =>
    [
        new(AltTriggerKeys, new(PageInput, InputState, 40, "也可在“快捷键”中设置。")),
    ];

    public const string PredictionOptions = "联想选项";
    public static readonly PresentedOptionKey PredictionKey = new(OptionDomain.Pinyin, "Prediction");

    public static bool ExpandPredictionOptions(IEnumerable<PresentedRow> rows, System.Func<PresentedOptionKey, bool> dirty) =>
        rows.Any(row => row.Dependency?.Controller == PredictionKey && dirty(row.Key));

    private static OptionDependency PredictionOff() =>
        new(new(OptionDomain.Pinyin, "Prediction"), "False", "打开“联想”后可用");
}
