namespace Fusion.Settings.Presentation;

public static partial class PresentationMap
{
    public const string CustomPhraseSaved = "已保存。";
    public const string CustomPhraseConflict = "短语文件已被修改。草稿已保留，请重新加载后再保存。";
    public const string CustomPhraseRewriteWarning = "保存会重写短语文件，可能丢失注释、原有排版或未识别的内容。";
    public const string CustomPhraseConfirmedByReload = "未收到保存确认。重新读取后确认修改已生效。";
    public const string CustomPhraseUnchangedByReload = "未收到保存确认。重新读取显示文件未变，已保留修改。";
    public const string CustomPhraseUncertain = "无法确认修改是否保存。草稿已保留，请重新加载核对。";
    public static string CustomPhraseLoadFailed(string reason) => $"无法加载自定义短语（{reason}）";
    public static string CustomPhraseSaveFailed(string reason) => $"未保存（{reason}）。修改已保留。";
    public static string CustomPhraseSaveResult(string message) => $"{PhraseCustom}：{message}";
}
