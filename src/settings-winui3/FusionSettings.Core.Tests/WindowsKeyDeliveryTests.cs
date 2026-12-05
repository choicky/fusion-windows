using System;
using System.IO;
using System.Text.RegularExpressions;
using Fusion.Settings.Model;

namespace Fusion.Settings.Tests;

internal static class WindowsKeyDeliveryTests
{
    internal static void Run()
    {
        Harness.Section("Windows key delivery: single keys and lists classify the stored binding");
        foreach (var (text, issue) in new[]
        {
            ("Control+7", KeyDeliveryIssue.Control), ("Alt+F8", KeyDeliveryIssue.Alt),
            ("Super+space", KeyDeliveryIssue.Windows),
            ("Control+Alt+F8", KeyDeliveryIssue.Control | KeyDeliveryIssue.Alt),
            ("Control_L", KeyDeliveryIssue.LoneModifier), ("Alt_R", KeyDeliveryIssue.LoneModifier),
            ("Super_L", KeyDeliveryIssue.LoneModifier), ("Shift_L", KeyDeliveryIssue.None),
            ("Shift_R", KeyDeliveryIssue.None), ("Shift+Tab", KeyDeliveryIssue.None),
            ("F8", KeyDeliveryIssue.None), ("", KeyDeliveryIssue.None),
        })
            Harness.CheckEqual(issue, WindowsKeyDelivery.Classify(KeyChord.Parse(text)!), text + " delivery classification");

        var single = TestSchema.Option("QuickPhraseKey", "Key", "semicolon");
        var list = TestSchema.Option("ForgetWord", "List|Key", "");
        Harness.CheckEqual(KeyDeliveryIssue.Control, WindowsKeyDelivery.ForValue(single, SettingsValue.Text("Control+7")),
            "the single editor uses the same warning policy");
        Harness.CheckEqual(KeyDeliveryIssue.Control | KeyDeliveryIssue.LoneModifier,
            WindowsKeyDelivery.ForValue(list, TestSchema.KeyList("Shift_L", "Control+7", "Alt_L", "F8")),
            "a list gathers the reasons supplied by every binding");
        Harness.CheckEqual(KeyDeliveryIssue.None,
            WindowsKeyDelivery.ForValue(TestSchema.Option("Note", "String", ""), SettingsValue.Text("Control+7")),
            "plain text is not a key binding");

        Harness.Section("Windows key delivery: the C# advisory matches the checked-in TIP gates");
        var map = ProtocolVersionTests.FindSource("src", "tsf", "key_map.cpp");
        var semantic = ProtocolVersionTests.FindSource("src", "tsf", "semantic.cpp");
        Harness.Check(map is not null && semantic is not null, "the native key paths are reachable");
        if (map is null || semantic is null)
            return;

        var nativeMap = File.ReadAllText(map);
        var nativeSemantic = File.ReadAllText(semantic);
        Harness.Check(Regex.IsMatch(nativeMap,
            @"if\s*\(ctrl\s*\|\|\s*alt\s*\|\|\s*win\)\s*return\s+action\s*;"),
            "translate_key returns before producing a keysym for Ctrl/Alt/Win");
        Harness.Check(Regex.IsMatch(nativeMap,
            @"action\.modifiers\s*=\s*\(shift\s*\?\s*1u\s*:\s*0u\)"),
            "Shift can accompany a delivered key");
        Harness.Check(Regex.IsMatch(nativeSemantic,
            @"if\s*\(action\.keysym\s*!=\s*kKeysymShiftL\s*&&\s*action\.keysym\s*!=\s*kKeysymShiftR\)\s*return\s+false\s*;"),
            "the lone modifier release gate permits the two Shift keys only");
    }
}
