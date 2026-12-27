using System.Collections.Generic;
using Fusion.Settings.Model;

namespace Fusion.Settings.Presentation;

public static partial class PresentationMap
{
    public const string CandidatePreviewLabel = "实时预览候选条";
    public const string CandidatePreviewDescription = "随下列设置即时变化。";
    public const string CandidatePreviewExpand = "预览展开";
    public const string CandidatePreviewCollapse = "收起预览";
    public const string CandidatePreviewInput = "nǐ hǎo";
    public const string FuzzyPageHelp = "允许把相近的拼音视为相同（如 z 与 zh）。";
    public const string MixedLettersHelp = "这些候选来自小写时匹配字母。不需要时可在“输入 → 模糊拼音”中关闭该项。";
    public const string SettingsSaved = "已保存";
    public const string LearnedWords = "学过的词";
    public const string SettingsWaiting = "等待后台空闲";
    public const string SettingsCommunicating = "正在通信…";

    public static string PendingSettings(int count) => $"有 {count} 项未保存";

    public static string KeyDeliveryWarning(KeyDeliveryIssue issues)
    {
        if (issues == KeyDeliveryIssue.None)
            return string.Empty;

        var reasons = new List<string>();
        if ((issues & KeyDeliveryIssue.Control) != 0)
            reasons.Add("Ctrl 组合");
        if ((issues & KeyDeliveryIssue.Alt) != 0)
            reasons.Add("Alt 组合");
        if ((issues & KeyDeliveryIssue.Windows) != 0)
            reasons.Add("Win 组合");
        if ((issues & KeyDeliveryIssue.LoneModifier) != 0)
            reasons.Add("单独使用的修饰键");

        return $"当前按键含 {string.Join("、", reasons)}，Windows 版收不到，请改用其他键。";
    }
}
