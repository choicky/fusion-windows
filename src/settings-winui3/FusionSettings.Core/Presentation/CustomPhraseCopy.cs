namespace Fusion.Settings.Presentation;

public static partial class PresentationMap
{
    public const string EditCustomPhrases = "编辑自定义短语";
    public const string CustomPhraseHelp = "输入设定的输入码时，常用语会出现在候选中。";
    public const string CustomPhraseKey = "输入码";
    public const string CustomPhraseOrder = "顺序";
    public const string CustomPhraseValue = "短语内容";
    public const string CustomPhraseEnabled = "启用";
    public const string CustomPhraseDisabled = "已停用";
    public const string CustomPhraseAdd = "新增短语";
    public const string CustomPhraseEdit = "编辑";
    public const string CustomPhraseDelete = "删除";
    public const string CustomPhraseApply = "确定";
    public const string CustomPhraseCancel = "取消";
    public const string CustomPhraseReload = "重新加载";
    public const string CustomPhraseDiscardAndReload = "丢弃并重新加载";
    public const string CustomPhraseConfirmReload = "重新加载会丢弃未保存的短语修改。";
    public const string CustomPhraseConfirmRewrite = "重写自定义短语文件？";
    public const string CustomPhraseSaveRewrite = "保存并重写";
    public const string CustomPhraseInvalidRow = "输入码只用英文字母，顺序须为 1 至 2147483647 的整数。";
    public const string CustomPhraseEmpty = "还没有自定义短语。";
    public const string CustomPhraseUnsaved = "未保存";
    public const string CustomPhraseSaved = SettingsSaved + "。";

    public static string CustomPhraseOrderLabel(int order) => $"{CustomPhraseOrder} {order}";
    public const string CustomPhraseNeedsReload = "短语文件需要重新读取，请重新加载。";
    public const string CustomPhraseConflict = "短语文件已被修改。草稿已保留，请重新加载后再保存。";
    public const string CustomPhraseRewriteWarning = "保存会重写短语文件，可能丢失注释、原有排版或未识别的内容。";
    public const string CustomPhraseConfirmedByReload = "未收到保存确认。重新读取后确认修改已生效。";
    public const string CustomPhraseUnchangedByReload = "未收到保存确认。重新读取显示文件未变，已保留修改。";
    public const string CustomPhraseUncertain = "无法确认修改是否保存。草稿已保留，请重新加载核对。";
    public static string CustomPhraseLoadFailed(string reason) => $"无法加载自定义短语（{reason}）";
    public static string CustomPhraseSaveFailed(string reason) => $"未保存（{reason}）。修改已保留。";
    public static string CustomPhraseSaveResult(string message) => $"{PhraseCustom}：{message}";
}
