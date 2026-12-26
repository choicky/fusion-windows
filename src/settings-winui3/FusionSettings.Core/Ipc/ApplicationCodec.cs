using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using Fusion.Settings.Model;

namespace Fusion.Settings.Ipc;

// API 6 uses the existing GetConfig/SetConfig tree. The migration marker and
// the built-in defaults are never part of a user's change set.
public sealed record ApplicationPolicy(bool Enabled, bool FirstOnly,
    IReadOnlyDictionary<string, ApplicationState> Rules);
public enum ApplicationState { English, Chinese, Disabled }

public static class ApplicationCodec
{
    public const string PolicyUri = "fcitx://config/fusion/applications";
    public const string RecentUri = "fcitx://config/fusion/recent";

    private static bool ValidName(string name) =>
        name.Length is > 4 and <= 255 && name.EndsWith(".exe", StringComparison.OrdinalIgnoreCase)
        && !name.Any(c => c < 32 || "\\/:*?\"<>|".Contains(c));

    public static SettingsValue Update(SettingsValue expected, SettingsValue next) =>
        SettingsValue.Map(("Expected", expected), ("Next", next));

    internal static SettingsValue Tree(ApplicationPolicy policy)
    {
        var rows = SettingsValue.Map(policy.Rules.Select(pair =>
            (pair.Key, SettingsValue.Text(pair.Value.ToString()))).ToArray());
        var value = SettingsValue.Map(("Enabled", SettingsValue.Text(policy.Enabled.ToString())),
            ("FirstOnly", SettingsValue.Text(policy.FirstOnly.ToString())), ("Rules", rows));
        return value;
    }

    public static SettingsValue Encode(ApplicationPolicy policy)
    {
        var value = Tree(policy);
        if (!TryPolicy(value, out _))
            throw new ArgumentException("Invalid application configuration.", nameof(policy));
        return value;
    }

    public static bool TryPolicy(SettingsValue value, out ApplicationPolicy? policy)
    {
        policy = null;
        if (value.Children.Count != 3 || !value.TryGet("Enabled", out var enabled)
            || enabled.Scalar is not ("True" or "False")
            || !value.TryGet("FirstOnly", out var first) || first.Scalar is not ("True" or "False")
            || !value.TryGet("Rules", out var rows) || !rows.IsMap)
            return false;
        var rules = new Dictionary<string, ApplicationState>(StringComparer.OrdinalIgnoreCase);
        foreach (var (name, state) in rows.Children)
        {
            if (!ValidName(name) || state.Scalar is not ("English" or "Chinese" or "Disabled")
                || !rules.TryAdd(name, Enum.Parse<ApplicationState>(state.Scalar)))
                return false;
        }
        policy = new(enabled.Scalar == "True", first.Scalar == "True", rules);
        return true;
    }

    public static bool TryRecent(SettingsValue value, out string[] names)
    {
        names = [];
        if (!value.IsMap)
            return false;
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var ordered = new string[value.Children.Count];
        for (int i = 0; i < ordered.Length; i++)
        {
            if (!value.TryGet(i.ToString(CultureInfo.InvariantCulture), out var leaf)
                || !ValidName(leaf.Scalar) || !seen.Add(leaf.Scalar))
                return false;
            ordered[i] = leaf.Scalar;
        }
        names = ordered;
        return true;
    }
}
