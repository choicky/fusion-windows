using System;
using System.Linq;

namespace Fusion.Settings.Model;

[Flags]
public enum KeyDeliveryIssue
{
    None = 0,
    Control = 1,
    Alt = 2,
    Windows = 4,
    LoneModifier = 8,
}

/// <summary>Advisory classification for the Windows key path documented in the daily-use guide.</summary>
/// <remarks>The TIP's translate_key gates Ctrl, Alt and Win; routes_release relays left and
/// right Shift. The native-path parity test keeps this client advisory tied to those rules.</remarks>
public static class WindowsKeyDelivery
{
    public static KeyDeliveryIssue Classify(KeyChord key)
    {
        var issue = KeyDeliveryIssue.None;
        foreach (var modifier in key.Modifiers)
        {
            issue |= modifier switch
            {
                "Control" => KeyDeliveryIssue.Control,
                "Alt" => KeyDeliveryIssue.Alt,
                "Super" => KeyDeliveryIssue.Windows,
                _ => KeyDeliveryIssue.None,
            };
        }

        if (key.Modifiers.Count == 0 && key.IsModifierOnly && key.KeyName is not ("Shift_L" or "Shift_R"))
            issue |= KeyDeliveryIssue.LoneModifier;

        return issue;
    }

    /// <summary>Reads the same single-key or ordered-list value as the editor, without changing it.</summary>
    public static KeyDeliveryIssue ForValue(OptionDescription option, SettingsValue value)
    {
        if (option.IsSingleKey)
            return KeyChord.Parse(value.Scalar) is { } key ? Classify(key) : KeyDeliveryIssue.None;
        if (option.IsKeyList)
            return KeyBindingList.FromValue(value).Items.Aggregate(KeyDeliveryIssue.None,
                (issues, chord) => issues | Classify(chord));
        return KeyDeliveryIssue.None;
    }
}
