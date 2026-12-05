using System.Collections.Generic;
using Fusion.Settings.Model;

namespace Fusion.Settings.Presentation;

public sealed record ShortcutPreset(string Group, string Name, PresentedOptionKey First, PresentedOptionKey Second,
                                    ShortcutPair Pair);

public static partial class PresentationMap
{
    public static IReadOnlyList<ShortcutPreset> ShortcutPresets { get; } =
    [
        Paging("减号等号", "minus", "equal"),
        Paging("左右中括号", "bracketleft", "bracketright"),
        Paging("逗号句号", "comma", "period"),
        Paging("Tab 与 Shift+Tab", "Shift+Tab", "Tab"),
        Preset(KeysCandidates, "分号、引号", "SecondCandidate", "ThirdCandidate", "semicolon", "apostrophe"),
    ];

    private static ShortcutPreset Paging(string name, string previousKey, string nextKey) =>
        Preset(KeysPaging, name, "PrevPage", "NextPage", previousKey, nextKey);

    private static ShortcutPreset Preset(string group, string name, string first, string second,
        string firstKey, string secondKey) =>
        new(group, name, new(OptionDomain.Pinyin, first), new(OptionDomain.Pinyin, second),
            new(KeyChord.Parse(firstKey)!, KeyChord.Parse(secondKey)!));
}
