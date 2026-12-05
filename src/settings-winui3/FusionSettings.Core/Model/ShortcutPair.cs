using System;

namespace Fusion.Settings.Model;

/// <summary>One shortcut in each of two ordered Fcitx key lists.</summary>
public sealed record ShortcutPair(KeyChord First, KeyChord Second)
{
    public bool IsChecked(KeyBindingList first, KeyBindingList second) =>
        first.Contains(First) && second.Contains(Second);

    /// <summary>Changes only membership of the supplied key, preserving every other entry and its order.</summary>
    /// <returns>True if the list changed.</returns>
    public static bool SetMembership(KeyBindingList list, KeyChord key, bool enabled)
    {
        ArgumentNullException.ThrowIfNull(list);
        ArgumentNullException.ThrowIfNull(key);
        if (enabled)
        {
            if (list.Contains(key))
                return false;
            list.Add(key);
            return true;
        }

        bool changed = false;
        for (var index = list.Count - 1; index >= 0; index--)
        {
            if (list[index].Equals(key))
            {
                list.RemoveAt(index);
                changed = true;
            }
        }

        return changed;
    }
}
