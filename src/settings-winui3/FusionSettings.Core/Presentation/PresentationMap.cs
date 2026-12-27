using System;
using System.Collections.Generic;
using System.Linq;

namespace Fusion.Settings.Presentation;

/// <summary>The display location and labels for a schema value. Enum labels are keyed by stored values.</summary>
public sealed record Placement(string Page, string Section, int Order, string? Label, string? Help = null,
                               IReadOnlyDictionary<string, string>? EnumLabels = null);

/// <summary>One row of an entry. Secondary rows use the primary labels unless the design names a separate control.</summary>
public sealed record PresentedRow(PresentedOptionKey Key, Placement Placement, bool IsSecondary,
                                  OptionDisplayForm Form, OptionDependency? Dependency);

/// <summary>The placement registry and fallback for options supplied by the Host schema.</summary>
public static partial class PresentationMap
{
    public const string PageInput = "input";
    public const string PageAppearance = "appearance";
    public const string PageMixed = "mixed";
    public const string PageAuxiliary = "auxiliary";
    public const string PageDictionaries = "dictionaries";
    public const string PagePhrases = "phrases";
    public const string PageKeys = "keys";
    public const string PageBackup = "backup";
    public const string PageAbout = "about";

    public const string Advanced = "高级";
    public const string Other = "其他设置";
    public const string InputMethods = "输入方式";
    public const string InputCandidates = "候选";
    public const string FuzzyOptions = "模糊拼音";
    public const string InputState = "中英文状态";
    public const string InputPreedit = "输入时的显示";
    public const string AppearanceWindow = "候选窗口";
    public const string AppearanceText = "文字";
    public const string MixedGroup = "中英混输";
    public const string AuxiliaryGroup = "辅助筛选";
    public const string DictionaryBase = "基础词库";
    public const string DictionaryEnglish = "中英混合输入";
    public const string DictionaryLearning = "自学习";
    public const string PhraseQuick = "快捷短语";
    public const string PhraseCustom = "自定义短语";
    public const string PhrasePunctuation = "标点";
    public const string KeysLanguage = "中英文切换";
    public const string KeysPaging = "翻页";

    public const string ShortcutLimitations = "Ctrl/Alt/Win 组合与单按其他修饰键暂不支持。单按 Shift 可切换中文和英文输入。";
    public const string LoneShiftGuide = "https://github.com/choicky/fusion-controller/blob/main/docs/windows-daily-use.md#lone-shift";
    public const string KeysCandidates = "选第二、三个候选";
    public const string KeysFunctions = "功能键";
    public const string KeysSwitch = "切换输入法";
    public const string KeysCustom = "自定义按键";

    private static readonly PresentationRegistry Registry = new(
        new[] { PageInput, PageAppearance, PageMixed, PageAuxiliary,
                PageDictionaries, PagePhrases, PageKeys, PageBackup, PageAbout },
        InputPlacements().Concat(AppearancePlacements()).Concat(MixedPlacements())
            .Concat(AuxiliaryPlacements()).Concat(DictionaryPlacements()).Concat(PhrasePlacements())
            .Concat(KeyPlacements()),
        InputSecondaryPlacements().Concat(DictionarySecondaryPlacements()).Concat(KeySecondaryPlacements()));

    public static OptionPresentation? Find(PresentedOptionKey key) => Registry.Find(key);

    public static Placement? FindPinyin(string optionName) => Find(new(OptionDomain.Pinyin, optionName))?.Primary;

    public static Placement? FindFuzzy(string optionName) => Find(new(OptionDomain.Fuzzy, optionName))?.Primary;

    public static Placement? FindGlobal(string container, string optionName) =>
        Find(new(OptionDomain.Global, container + "/" + optionName))?.Primary;

    /// <summary>Whether a known option appears as a regular, advanced or unsupported setting.</summary>
    public static bool Covers(PresentedOptionKey key) =>
        Find(key) is not null || IsUnsupported(key) || FallbackEntry(key) is not null;

    public static string? FallbackEntry(PresentedOptionKey key) => key.Domain switch
    {
        OptionDomain.Global when key.Name.StartsWith("Hotkey/", StringComparison.Ordinal) => PageKeys,
        OptionDomain.Pinyin or OptionDomain.Fuzzy or OptionDomain.Global => PageInput,
        OptionDomain.Presentation => PageAppearance,
        OptionDomain.Punctuation => PagePhrases,
        _ => null,
    };

    /// <summary>Returns placements in the requested entry for the options known to the loaded Host.</summary>
    public static IEnumerable<PresentedRow> RowsFor(string entry, IEnumerable<PresentedOptionKey> available)
    {
        foreach (var key in available)
        {
            if (IsUnsupported(key))
            {
                continue;
            }

            var mapped = Find(key);
            if (mapped is null)
            {
                if (FallbackEntry(key) == entry)
                {
                    yield return new(key, new(entry, Other, int.MaxValue, null), false, OptionDisplayForm.Normal, null);
                }

                continue;
            }

            if (mapped.Primary.Page == entry)
            {
                yield return new(key, mapped.Primary, false, mapped.Form, mapped.Dependency);
            }

            foreach (var secondary in mapped.Secondary.Where(secondary => secondary.Page == entry))
            {
                var location = new Placement(entry, secondary.Section, secondary.Order,
                    key == AltTriggerKeys && entry == PageInput ? "中英文切换键" : mapped.Primary.Label, secondary.Help, mapped.Primary.EnumLabels);
                yield return new(key, location, true, OptionDisplayForm.Normal, mapped.Dependency);
            }
        }
    }

    private static PrimaryOptionPlacement Place(OptionDomain domain, string key, string page, string section,
        int order, string? label, string? help, IReadOnlyDictionary<string, string>? labels = null,
        OptionDependency? dependency = null, OptionDisplayForm form = OptionDisplayForm.Normal) =>
        new(new(domain, key), new(page, section, order, label, help, labels), form, dependency);

    private static PrimaryOptionPlacement Place(OptionDomain domain, string key, string page, string section,
        int order, string? label) => Place(domain, key, page, section, order, label, null);
}
