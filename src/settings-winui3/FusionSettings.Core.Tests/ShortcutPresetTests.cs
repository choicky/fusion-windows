using System;
using System.Linq;
using Fusion.Settings.Model;
using Fusion.Settings.Presentation;

namespace Fusion.Settings.Tests;

internal static class ShortcutPresetTests
{
    internal static void Run()
    {
        Harness.Section("shortcut presets: change just a pair in the existing ordered lists");
        foreach (var preset in PresentationMap.ShortcutPresets)
        {
            string first = preset.Pair.First.ToString();
            string second = preset.Pair.Second.ToString();
            var left = KeyBindingList.FromValue(TestSchema.KeyList("F10", first, "F11"));
            var right = KeyBindingList.FromValue(TestSchema.KeyList("F12", "F9"));
            Harness.Check(!preset.Pair.IsChecked(left, right), $"{preset.Name}: one key is not checked");
            Harness.Check(!ShortcutPair.SetMembership(left, preset.Pair.First, true),
                $"{preset.Name}: enabling preserves the existing key and its position");
            Harness.Check(ShortcutPair.SetMembership(right, preset.Pair.Second, true),
                $"{preset.Name}: enabling adds the missing key");
            Harness.Check(preset.Pair.IsChecked(left, right), $"{preset.Name}: both keys are checked");
            Harness.CheckEqual($"F10,{first},F11", Join(left), $"{preset.Name}: first list order is preserved");
            Harness.CheckEqual($"F12,F9,{second}", Join(right), $"{preset.Name}: new key is appended");
            right.Add(preset.Pair.Second);
            Harness.Check(ShortcutPair.SetMembership(left, preset.Pair.First, false),
                $"{preset.Name}: first key removed");
            Harness.Check(ShortcutPair.SetMembership(right, preset.Pair.Second, false),
                $"{preset.Name}: all occurrences of the second key are removed");
            Harness.Check(!preset.Pair.IsChecked(left, right), $"{preset.Name}: neither key is checked");
            Harness.CheckEqual("F10,F11", Join(left), $"{preset.Name}: unrelated first-list keys survive");
            Harness.CheckEqual("F12,F9", Join(right), $"{preset.Name}: unrelated second-list keys survive");
            Harness.Check(!ShortcutPair.SetMembership(right, preset.Pair.Second, false),
                $"{preset.Name}: removal is idempotent");
        }
    }

    private static string Join(KeyBindingList list) => string.Join(",", list.Items.Select(key => key.ToString()));
}
