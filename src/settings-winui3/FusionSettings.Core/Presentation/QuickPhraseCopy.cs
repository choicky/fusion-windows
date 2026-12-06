namespace Fusion.Settings.Presentation;

public static partial class PresentationMap
{
    public const string EditQuickPhrases = "编辑快捷短语";
    public const string QuickPhraseHelp = "输入输入码后，短语会出现在候选中。保存只写入你自己的副本，安装目录中的文件不会被修改。";
    public const string QuickPhraseSets = "短语集";
    public const string QuickPhraseKeyword = "输入码";
    public const string QuickPhraseValue = "短语内容";
    public const string QuickPhraseAdd = "新增短语";
    public const string QuickPhraseEdit = "编辑";
    public const string QuickPhraseDelete = "删除";
    public const string QuickPhraseApply = "确定";
    public const string QuickPhraseCancel = "取消";
    public const string QuickPhraseRestore = "恢复默认";
    public const string QuickPhraseEnable = "启用";
    public const string QuickPhraseDisable = "停用";
    public const string QuickPhraseReload = "重新加载";
    public const string QuickPhraseDiscardAndReload = "丢弃并重新加载";
    public const string QuickPhraseConfirmReload = "重新加载会丢弃未保存的短语修改。";
    public const string QuickPhraseConfirmRestore = "恢复默认会先备份你的副本，然后删除它。";
    public const string QuickPhraseConfirmSwitchSet = "切换短语集会丢弃未保存的修改。";
    public const string QuickPhraseConfirmLossTitle = "丢弃无法读取的行并保存？";
    public const string QuickPhraseSaveAndDrop = "保存并丢弃";
    public const string QuickPhraseFormattingNote = "保存将规范化文件格式。";
    public const string QuickPhraseEmpty = "这个短语集还没有短语。";
    public const string QuickPhraseBlankPhrase = "空短语";
    public const string QuickPhraseUserCopy = "你的副本";
    public const string QuickPhraseInstalledCopy = "安装的短语集";
    public const string QuickPhraseNotCreated = "尚未创建";
    public const string QuickPhraseSaved = SettingsSaved + "。";
    public const string QuickPhraseNeedsReload = "短语文件需要重新读取，请重新加载。";
    public const string QuickPhraseConflict = "短语文件已被修改。草稿已保留，请重新加载后再保存。";
    public const string QuickPhraseConfirmedByReload = "未收到保存确认。重新读取后确认修改已生效。";
    public const string QuickPhraseUnchangedByReload = "未收到保存确认。重新读取显示文件未变，已保留修改。";
    public const string QuickPhraseUncertain = "无法确认修改是否保存。草稿已保留，请重新加载核对。";
    public const string QuickPhraseRestored = "已恢复默认；你的副本已备份。";
    public const string QuickPhraseAlreadyDefault = "没有你的副本，已是默认内容。";
    public const string QuickPhraseNoSet = "尚未选择短语集。";
    public const string QuickPhraseInvalidEntry = "输入码不能为空；新增或修改时短语内容不能为空。";

    public static string QuickPhraseSkippedNote(int lines) =>
        $"文件中有 {lines} 行无法读取；保存时会丢弃。";
    public static string QuickPhraseSkippedWarning(int lines) =>
        $"文件中有 {lines} 行无法读取，保存会丢弃这些行。";
    public static string QuickPhraseEnabled(string name) => $"已启用「{name}」。";
    public static string QuickPhraseDisabled(string name) => $"已停用「{name}」。";
    public static string QuickPhraseToggleUncertain(string name) =>
        $"无法确认「{name}」是否已切换。已重新读取列表。";
    public static string QuickPhraseLoadFailed(string reason) => $"无法加载快捷短语（{reason}）。";
    public static string QuickPhraseActionFailed(string reason) => $"未完成（{reason}）。";
    public static string QuickPhraseSaveFailed(string reason) => $"未保存（{reason}）。修改已保留。";
    public static string QuickPhraseSaveResult(string message) => $"{PhraseQuick}：{message}";
}
