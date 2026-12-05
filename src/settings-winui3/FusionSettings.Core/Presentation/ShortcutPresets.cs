using System.Collections.Generic;
using System.Linq;
using Fusion.Settings.Model;

namespace Fusion.Settings.Presentation;

/// <summary>The keys a preset controls in one ordered settings list.</summary>
public sealed record ShortcutPresetBinding(PresentedOptionKey Option, IReadOnlyList<KeyChord> Keys)
{
    public bool IsChecked(KeyBindingList bindings) => Keys.All(bindings.Contains);

    /// <summary>Updates just the keys from this preset and reports whether the list changed.</summary>
    public bool Apply(KeyBindingList bindings, bool enabled)
    {
        bool changed = false;
        foreach (var key in Keys)
            changed |= bindings.SetMembership(key, enabled);
        return changed;
    }
}

public sealed record ShortcutPreset(string Group, string Name, string? Description,
                                    IReadOnlyList<ShortcutPresetBinding> Bindings);

public static partial class PresentationMap
{
    public static IReadOnlyList<ShortcutPreset> ShortcutPresets { get; } =
    [
        new(KeysLanguage, ShiftPresetLabel, ShiftPresetDescription,
            [new(AltTriggerKeys, [KeyChord.Parse("Shift_L")!])]),
        Paging("减号等号", "minus", "equal"),
        Paging("左右中括号", "bracketleft", "bracketright"),
        Paging("逗号句号", "comma", "period"),
        Paging("Tab 与 Shift+Tab", "Shift+Tab", "Tab"),
        Preset(KeysCandidates, "分号、引号", null, "SecondCandidate", "ThirdCandidate", "semicolon", "apostrophe"),
    ];

    private static ShortcutPreset Paging(string name, string previousKey, string nextKey) =>
        Preset(KeysPaging, name, "勾选即把这一对加入翻页键。", "PrevPage", "NextPage", previousKey, nextKey);

    private static ShortcutPreset Preset(string group, string name, string? description,
        string first, string second, string firstKey, string secondKey) =>
        new(group, name, description,
        [
            new(new(OptionDomain.Pinyin, first), [KeyChord.Parse(firstKey)!]),
            new(new(OptionDomain.Pinyin, second), [KeyChord.Parse(secondKey)!]),
        ]);
}
