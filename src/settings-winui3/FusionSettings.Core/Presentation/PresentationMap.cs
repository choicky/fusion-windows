using System;
using System.Collections.Generic;
using System.Linq;

namespace Fusion.Settings.Presentation;

/// <summary>Where one option appears, and how it is described.</summary>
/// <param name="EnumLabels">
/// Chinese display text for an enum's stored values, keyed by the stored value. The stored
/// value itself is never translated: it is what the configuration file contains and what
/// the Host reads back, so a saved profile never depends on the display language. A value
/// with no entry keeps whatever the Host supplied.
/// </param>
public sealed record Placement(string Page, string Section, int Order, string Label, string? Help = null,
                               IReadOnlyDictionary<string, string>? EnumLabels = null);

/// <summary>
/// The one table that decides where each official option lives in the accepted
/// navigation. It is presentation only: types, defaults and constraints come from the
/// Host schema, so nothing here can invent an option or a default.
/// </summary>
/// <remarks>
/// An option with no entry here is still reachable — the pages render it under
/// "更多设置" of its own configuration — so a Host that adds a field never becomes
/// invisible. The table only decides placement and wording.
/// </remarks>
public static partial class PresentationMap
{
    public const string PageMethods = "methods";
    public const string PageKeys = "keys";
    public const string PageCandidates = "candidates";
    public const string PageAbout = "about";
    public const string PageDictionaries = "dictionaries";

    private static readonly PresentationRegistry Registry = new(
        new[] { PageMethods, PageKeys, PageCandidates, PageAbout, PageDictionaries },
        CandidatePlacements().Concat(KeyPlacements()).Concat(DictionaryPlacements()));

    // Existing pages consume the primary placement while the navigation is migrated.
    public static IReadOnlyDictionary<string, Placement> Pinyin { get; } = Primary(OptionDomain.Pinyin);
    public static IReadOnlyDictionary<string, Placement> Fuzzy { get; } = Primary(OptionDomain.Fuzzy);
    public static IReadOnlyDictionary<string, Placement> Global { get; } = Primary(OptionDomain.Global);
    public static IReadOnlyDictionary<string, Placement> Presentation { get; } = Primary(OptionDomain.Presentation);

    /// <summary>Checks whether a schema option is registered or has an entry fallback.</summary>
    public static bool Covers(PresentedOptionKey key) =>
        Registry.Find(key) is not null || FallbackEntry(key) is not null;

    private static string? FallbackEntry(PresentedOptionKey key) => key.Domain switch
    {
        OptionDomain.Pinyin or OptionDomain.Fuzzy or OptionDomain.Global or OptionDomain.Presentation =>
            PageCandidates,
        _ => null,
    };

    private static Dictionary<string, Placement> Primary(OptionDomain domain) =>
        Registry.Options.Where(option => option.Key.Domain == domain)
            .ToDictionary(option => option.Key.Name, option => option.Primary, StringComparer.Ordinal);

    private static Placement? Find(OptionDomain domain, string name) =>
        Registry.Find(new(domain, name))?.Primary;

    /// <summary>Section order within a page; anything unknown sorts last.</summary>
    public static readonly IReadOnlyList<string> KeysSections = new[]
    {
        "翻页", "候选导航", "候选选择", "上屏", "短语选字", "快捷短语", "辅助筛选", "学习",
        "系统快捷键", "系统回退翻页", "更多设置",
    };

    /// <summary>
    /// Section order within 候选与输入. 英文候选与混输 and 辅助筛选 sit next to 候选 because
    /// they decide which candidates exist and how they are narrowed, not how they are drawn.
    /// </summary>
    public static readonly IReadOnlyList<string> CandidateSections = new[]
    {
        "候选窗口", "候选", "英文候选与混输", "辅助筛选", "预编辑", "学习", "双拼",
        "系统输入行为", "更多设置",
    };

    public static Placement? FindPinyin(string optionName) =>
        Find(OptionDomain.Pinyin, optionName);

    public static Placement? FindFuzzy(string optionName) =>
        Find(OptionDomain.Fuzzy, optionName);

    public static Placement? FindGlobal(string container, string optionName) =>
        Find(OptionDomain.Global, container + "/" + optionName);

    public static Placement? FindPresentation(string optionName) =>
        Find(OptionDomain.Presentation, optionName);

    /// <summary>
    /// The two 系统输入行为 rows that share one enumeration, <c>PropertyPropagatePolicy</c>
    /// (<c>inputcontextmanager.h</c>: All, Program, No). Both are already on the page; without
    /// a label their three values are the last English enumeration values it shows.
    /// </summary>
    private static Dictionary<string, string> PropagatePolicy() =>
        new Dictionary<string, string>(StringComparer.Ordinal)
        {
            ["All"] = "所有",
            ["Program"] = "程序",
            ["No"] = "否",
        };

    /// <summary>Options that are links to other tools rather than values.</summary>
    public static readonly IReadOnlyDictionary<string, string> ExternalToolReason =
        new Dictionary<string, string>(StringComparer.Ordinal)
        {
            ["CustomPhrase"] = "自定义短语编辑器尚未在 Windows 上提供。",
            ["Punctuation"] = "标点映射编辑器尚未在 Windows 上提供。",
            ["Chttrans"] = "简繁转换组件（chttrans）未包含在本安装包中。",
            ["QuickPhrase"] = "快捷短语编辑器尚未在 Windows 上提供。",
        };
}
