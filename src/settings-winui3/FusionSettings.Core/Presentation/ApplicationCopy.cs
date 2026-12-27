namespace Fusion.Settings.Presentation;

public static partial class PresentationMap
{
    public const string Applications = "按应用设置";
    public const string ApplicationSwitch = "按应用使用不同的默认状态";
    public const string Timing = "何时套用";
    public const string EveryVisit = "每次切入应用都套用";
    public const string FirstVisit = "只在首次套用";
    public const string TerminalList = "哪些终端默认使用英文？";
    public const string ApplicationList = "应用列表";
    public const string ApplicationHelp = "同一应用的所有窗口共用一个状态。手动切换后，到下次套用时才改回。";
    public const string ApplicationUnavailable = "无法读取应用设置，请重新加载。";
    public const string ApplicationConflict = "应用设置已在别处修改。草稿已保留，可重新加载当前设置。";
    public const string ApplicationSaved = "已保存。";
    public const string InvalidApplication = "请检查程序文件名。只填写以 .exe 结尾的文件名，不含路径。";
    public const string Chinese = "中文";
    public const string English = "英文";
    public const string DisableRule = "不单独设置";
    public const string RemoveRule = "移除";
    public const string Browse = "浏览程序文件…";
    public const string RecentHelp = "选择最近用本输入法打过字的应用，或输入程序文件名。";
    public const string ReloadRules = "重新加载当前设置（放弃应用列表和套用方式的修改）";
    public const string AllShared = "所有应用共用状态时，切回应用不会重置状态。";
    public static string ApplicationCount(int count) => $"已设置 {count} 个应用";
}
