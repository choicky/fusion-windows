using Fusion.Settings.Ipc;

namespace Fusion.Settings.Model;

public sealed class TraditionalOutput
{
    public const string Uri = "fcitx://config/addon/chttrans";
    private readonly SettingsValue _baseline;
    private readonly int _index;
    private readonly bool _enabled;

    public string[] Profiles { get; }
    public string Problem { get; }
    public bool Enabled { get; internal set; }
    public int Profile { get; internal set; }
    public bool SwitchChanged => Enabled != _enabled;
    internal bool Repair { get; set; }
    public bool ProfileChanged => Repair || Profile != _index;
    public bool HasChanges => SwitchChanged || ProfileChanged;
    public bool RequiresReload { get; internal set; }

    private TraditionalOutput(SettingsValue baseline, string[] profiles, int index, bool enabled, string problem)
    {
        _baseline = baseline;
        Profiles = profiles;
        _index = Profile = index;
        _enabled = Enabled = enabled;
        Problem = problem;
    }

    public static TraditionalOutput? Read(SettingsValue value)
    {
        if (!value.TryGet("Enabled", out var flag) || flag.Scalar is not ("True" or "False") ||
            !value.TryGet("Problem", out var reason) || reason.IsMap ||
            !value.TryGet("Profiles", out var labels) || !labels.IsMap ||
            !value.TryGet("Profile", out var current) || !labels.Children.ContainsKey(current.Scalar))
            return null;
        var names = new string[labels.Children.Count];
        foreach (var (key, name) in labels.Children)
        {
            if (!int.TryParse(key, out int i) || i < 0 || i >= names.Length ||
                key != i.ToString(System.Globalization.CultureInfo.InvariantCulture) || name.Scalar.Length == 0)
                return null;
            names[i] = name.Scalar;
        }
        return new(value, names, int.Parse(current.Scalar, System.Globalization.CultureInfo.InvariantCulture),
            flag.Scalar == "True", reason.Scalar);
    }

    internal SettingsValue Update() => ApplicationCodec.Update(_baseline, SettingsValue.Map(
        ("Enabled", SettingsValue.Text(Enabled.ToString())),
        ("Profile", SettingsValue.Text(Profile.ToString(System.Globalization.CultureInfo.InvariantCulture)))));

    internal void Revert()
    {
        Enabled = _enabled;
        Repair = false;
        Profile = _index;
    }
}
