using System.Linq;
using Fusion.Settings.Model;
using Fusion.Settings.Presentation;

namespace Fusion.Settings.Tests;

internal static class ShortcutPresetTests
{
    internal static void Run()
    {
        Harness.Section("shortcut presets: edit only their keys in the existing ordered lists");
        foreach (var preset in PresentationMap.ShortcutPresets.Where(item => item.Bindings.Count == 2))
        {
            var firstBinding = preset.Bindings[0];
            var secondBinding = preset.Bindings[1];
            var firstKey = firstBinding.Keys.Single();
            var secondKey = secondBinding.Keys.Single();
            var left = KeyBindingList.FromValue(TestSchema.KeyList("F10", firstKey.ToString(), "F11"));
            var right = KeyBindingList.FromValue(TestSchema.KeyList("F12", "F9"));
            bool IsChecked() => firstBinding.IsChecked(left) && secondBinding.IsChecked(right);

            Harness.Check(!IsChecked(), $"{preset.Name}: one key is not checked");
            Harness.Check(!firstBinding.Apply(left, true),
                $"{preset.Name}: enabling preserves the existing key and its position");
            Harness.Check(secondBinding.Apply(right, true), $"{preset.Name}: enabling adds the missing key");
            Harness.Check(IsChecked(), $"{preset.Name}: both keys are checked");
            Harness.CheckEqual($"F10,{firstKey},F11", Join(left), $"{preset.Name}: first list order is preserved");
            Harness.CheckEqual($"F12,F9,{secondKey}", Join(right), $"{preset.Name}: new key is appended");
            right.Add(secondKey);
            Harness.Check(firstBinding.Apply(left, false), $"{preset.Name}: first key removed");
            Harness.Check(secondBinding.Apply(right, false), $"{preset.Name}: all occurrences of the second key are removed");
            Harness.Check(!IsChecked(), $"{preset.Name}: neither key is checked");
            Harness.CheckEqual("F10,F11", Join(left), $"{preset.Name}: unrelated first-list keys survive");
            Harness.CheckEqual("F12,F9", Join(right), $"{preset.Name}: unrelated second-list keys survive");
            Harness.Check(!secondBinding.Apply(right, false), $"{preset.Name}: removal is idempotent");
        }

        var shift = PresentationMap.ShortcutPresets.First();
        Harness.CheckEqual(PresentationMap.KeysLanguage, shift.Group, "the language-switch preset is first");
        var shiftBinding = shift.Bindings.Single();
        Harness.CheckEqual(new PresentedOptionKey(OptionDomain.Global, "Hotkey/AltTriggerKeys"),
            shiftBinding.Option, "the checkbox edits the global AltTriggerKeys list");
        Harness.CheckEqual("Shift_L", shiftBinding.Keys.Single().ToString(),
            "the preset contains exactly the verified packaged Host default");
        var placement = PresentationMap.Find(shiftBinding.Option)!;
        Harness.CheckEqual(OptionDisplayForm.PresetCheckbox, placement.Form, "the primary is a preset checkbox");
        Harness.CheckEqual(PresentationMap.KeysLanguage, placement.Primary.Section, "the primary is in 中英文切换");
        Harness.CheckEqual(PresentationMap.KeysCustom, placement.Secondary.Single(row => row.Page == PresentationMap.PageKeys).Section,
            "the same option is editable in 自定义按键");

        var existing = KeyBindingList.FromValue(TestSchema.KeyList("F8", "Shift_L", "Shift_R"));
        Harness.Check(shiftBinding.IsChecked(existing), "an existing Shift_L checks the preset");
        Harness.Check(!shiftBinding.Apply(existing, true), "checking does not duplicate or move an existing Shift_L");
        Harness.CheckEqual("F8,Shift_L,Shift_R", Join(existing), "existing order is preserved");
        Harness.Check(shiftBinding.Apply(existing, false), "unchecking removes Shift_L");
        Harness.CheckEqual("F8,Shift_R", Join(existing), "unchecking preserves other keys, including Shift_R, in order");
        Harness.Check(!shiftBinding.IsChecked(existing), "Shift_R alone leaves the left Shift preset unchecked");
        Harness.Check(shiftBinding.Apply(existing, true), "checking adds Shift_L when missing");
        Harness.CheckEqual("F8,Shift_R,Shift_L", Join(existing), "the missing key is appended");
        Harness.Check(shiftBinding.IsChecked(existing), "the added key checks the preset");

        var multiple = new ShortcutPresetBinding(shiftBinding.Option,
            [KeyChord.Parse("Shift_L")!, KeyChord.Parse("Shift_R")!]);
        var partial = KeyBindingList.FromValue(TestSchema.KeyList("F8", "Shift_R", "F9"));
        Harness.Check(!multiple.IsChecked(partial), "one member of a multi-key preset is not checked");
        Harness.Check(multiple.Apply(partial, true), "adding a multi-key preset inserts just the missing key");
        Harness.CheckEqual("F8,Shift_R,F9,Shift_L", Join(partial), "the existing preset member retains its position");
        Harness.Check(multiple.IsChecked(partial), "all preset members now appear");
        Harness.Check(multiple.Apply(partial, false), "removing a multi-key preset removes both members");
        Harness.CheckEqual("F8,F9", Join(partial), "multi-key removal preserves other keys and order");
    }

    private static string Join(KeyBindingList list) => string.Join(",", list.Items.Select(key => key.ToString()));
}
