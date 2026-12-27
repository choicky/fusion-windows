using System;
using System.Collections.Generic;
using System.Linq;
using System.Text;
using Fusion.Settings.Ipc;

namespace Fusion.Settings.Model;

public sealed class ApplicationDraft
{
    private readonly Dictionary<string, ApplicationState> _builtIn;
    private readonly Dictionary<string, ApplicationState> _rules;
    private readonly ApplicationPolicy _initial;
    public SettingsValue Baseline { get; }
    public ApplicationPolicy Defaults { get; }
    public IReadOnlyList<string> Recent { get; }
    public IReadOnlyList<string> TerminalLabels { get; }
    public bool Enabled { get; internal set; }
    public bool FirstOnly { get; internal set; }
    public bool RequiresReload { get; internal set; }
    public string? InvalidName { get; internal set; }
    public bool HasChanges => !Submitted.Equals(Baseline);
    public bool SwitchChanged => Enabled != _initial.Enabled;
    public bool TimingChanged => FirstOnly != _initial.FirstOnly;
    public bool Changed(string name) => _initial.Rules.TryGetValue(name, out var before) !=
        _rules.TryGetValue(name, out var after) || before != after;

    public IEnumerable<string> Names => _rules.Keys.Concat(Recent.Where(IsBuiltIn))
        .Distinct(StringComparer.OrdinalIgnoreCase).Order(StringComparer.OrdinalIgnoreCase);
    public int Count => Names.Count(name => State(name) != ApplicationState.Disabled);
    public bool IsBuiltIn(string name) => _builtIn.ContainsKey(name);
    public ApplicationState State(string name) => _rules.TryGetValue(name, out var state)
        ? state : _builtIn[name];

    internal SettingsValue Submitted => ApplicationCodec.Tree(new(Enabled, FirstOnly, _rules));

    private ApplicationDraft(SettingsSnapshot snapshot, ApplicationPolicy current,
        ApplicationPolicy defaults, Dictionary<string, ApplicationState> builtIn, string[] recent)
    {
        Baseline = snapshot.Values;
        _initial = current;
        Defaults = defaults;
        _builtIn = builtIn;
        // Older API 6 Hosts only supply the executable names.
        var labels = snapshot.FindRootOption("Rules")!.Properties;
        labels.TryGet("TerminalLabels", out var names);
        TerminalLabels = builtIn.Keys.Select(key =>
            names.TryGet(key, out var label) && label.Scalar.Length > 0 ? label.Scalar : key)
            .Distinct(StringComparer.Ordinal).Order(StringComparer.OrdinalIgnoreCase).ToArray();
        Recent = recent;
        _rules = new(StringComparer.OrdinalIgnoreCase);
        Revert();
    }

    public static ApplicationDraft? Read(SettingsSnapshot snapshot, string[] recent)
    {
        if (!ApplicationCodec.TryPolicy(snapshot.Values, out var policy) ||
            snapshot.FindRootOption("Rules") is not { } rules ||
            snapshot.FindRootOption("Enabled") is not { } enabled ||
            snapshot.FindRootOption("FirstOnly") is not { } timing ||
            !rules.Properties.TryGet("BuiltIn", out var preset) || !preset.IsMap ||
            !ApplicationCodec.TryPolicy(SettingsValue.Map(("Enabled", enabled.DefaultValue),
                ("FirstOnly", timing.DefaultValue), ("Rules", rules.DefaultValue)), out var defaults) ||
            !ApplicationCodec.TryPolicy(snapshot.Values.WithPath(["Rules"], preset), out var builtIn))
            return null;
        return new(snapshot, policy!, defaults!, new(builtIn!.Rules, StringComparer.OrdinalIgnoreCase), recent);
    }

    internal void Set(string name, ApplicationState? state)
    {
        if (state is null || (_builtIn.TryGetValue(name, out var preset) && state == preset &&
            !_initial.Rules.ContainsKey(name) && Recent.Contains(name, StringComparer.OrdinalIgnoreCase)))
            _rules.Remove(name);
        else
            _rules[name] = state.Value;
    }

    internal void Revert()
    {
        Enabled = _initial.Enabled;
        FirstOnly = _initial.FirstOnly;
        _rules.Clear();
        foreach (var pair in _initial.Rules)
            _rules.Add(pair.Key, pair.Value);
        InvalidName = null;
    }

    // Host validation reports only the index in UTF-8 map order.
    internal void Refused(string index)
    {
        if (int.TryParse(index, out var row) && row >= 0)
            InvalidName = _rules.Keys.OrderBy(name => Convert.ToHexString(Encoding.UTF8.GetBytes(name)),
                StringComparer.Ordinal).ElementAtOrDefault(row);
    }
}
