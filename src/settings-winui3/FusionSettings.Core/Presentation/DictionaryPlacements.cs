using System;
using System.Collections.Generic;
using Fusion.Settings.Model;

namespace Fusion.Settings.Presentation;

public static partial class PresentationMap
{
    public const string DictionarySwitchHint = "开关后立即生效，不用点“保存”。";

    // Only the composition refusal identifies a live input. Other Busy replies can
    // mean a concurrent request. A lost reply or a failed reload may follow a write.
    public static (string Message, bool Success) DictionarySwitchResult(
        string label, bool enabled, SettingsStatus status, string error) => status switch
    {
        SettingsStatus.Ok => (label + (enabled ? "：已启用，立即生效。" : "：已停用，立即生效。"), true),
        SettingsStatus.Busy when error.StartsWith("A composition is in progress.", StringComparison.Ordinal)
            => ("词库没有改变：正在输入中。请先完成或取消输入，再试一次。", false),
        SettingsStatus.Busy => ("词库没有改变：输入法正忙。请稍后再试。", false),
        SettingsStatus.Indeterminate => ("词库可能已改变。请重新加载，确认词库状态。", false),
        _ => ("词库没有改变。请检查输入法后台和词库文件，再试一次。", false),
    };

    public const string DictionaryPendingInstall = "已下载，等待安装";
    public const string DictionaryRetryInstall = "重试安装";

    public const string DictionaryGeneral = "通用词库";
    public const string DictionaryProperNoun = "专有名词词库";
    public const string DictionaryGeneralRecommendation = "通用词库使用建议";
    public const string DictionaryTerms = "许可证与来源";
    public const string DictionaryLicense = "许可证";
    public const string DictionarySource = "项目主页";
    public const string DictionarySourceRevision = "来源版本";
    public const string DictionaryAttribution = "署名";
    public const string DictionaryModifications = "改动说明";
    public const string DictionaryLimitations = "使用限制";
    public const string DictionaryFullNotice = "声明全文";
    public const string DictionaryFullLicense = "许可证全文";

    public static string DictionaryGeneralWarning(IReadOnlyList<string> enabled) =>
        "已启用多个通用词库：" + string.Join("、", enabled);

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
