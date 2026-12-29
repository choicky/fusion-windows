using System;
using System.Linq;
using System.Collections.Generic;
using Fusion.Settings.Model;
using Fusion.Settings.Presentation;

namespace Fusion.Settings.Workspace;

/// <summary>One schema field over the workspace draft, independent of where it is rendered.</summary>
public sealed class WorkspaceOption
{
    private readonly SettingsWorkspace _workspace;
    private readonly SettingsTarget _target;
    private readonly string? _nestedType;
    private readonly string _path;

    private WorkspaceOption(SettingsWorkspace workspace, SettingsTarget target,
        OptionDescription option, string path, string? nestedType)
    {
        _workspace = workspace;
        _target = target;
        Description = option;
        _path = path;
        _nestedType = nestedType;
    }

    public OptionDescription Description { get; }

    /// <summary>Resolves the field through the schema that owns it, or returns null if absent.</summary>
    public static WorkspaceOption? Bind(SettingsWorkspace workspace, PresentedOptionKey key)
    {
        if (key.Domain == OptionDomain.Punctuation)
        {
            return BindTo(workspace, SettingsTarget.PunctuationOptions, key.Name);
        }

        if (key.Domain == OptionDomain.Global)
        {
            return BindTo(workspace, SettingsTarget.Global, key.Name);
        }

        if (key.Domain == OptionDomain.Presentation)
        {
            return BindTo(workspace, SettingsTarget.Presentation, key.Name);
        }

        if (key.Domain is OptionDomain.Pinyin or OptionDomain.Fuzzy)
        {
            var path = key.Domain == OptionDomain.Fuzzy ? "Fuzzy/" + key.Name : key.Name;
            return BindTo(workspace, SettingsTarget.Pinyin, path) ??
                   BindTo(workspace, SettingsTarget.Shuangpin, path);
        }

        return null;
    }

    /// <summary>Enumerates the editable schema once, including external option links.</summary>
    public static IEnumerable<PresentedOptionKey> Keys(SettingsWorkspace workspace)
    {
        var pinyin = GetKeys(workspace.SnapshotFor(SettingsTarget.Pinyin), OptionDomain.Pinyin)
            .Concat(GetKeys(workspace.SnapshotFor(SettingsTarget.Shuangpin), OptionDomain.Pinyin));
        return pinyin.Concat(GetKeys(workspace.SnapshotFor(SettingsTarget.Global), OptionDomain.Global))
            .Concat(GetKeys(workspace.SnapshotFor(SettingsTarget.Presentation), OptionDomain.Presentation))
            .Concat(GetKeys(workspace.SnapshotFor(SettingsTarget.PunctuationOptions), OptionDomain.Punctuation))
            .Distinct();
    }

    private static IEnumerable<PresentedOptionKey> GetKeys(SettingsSnapshot? snapshot, OptionDomain domain)
    {
        if (snapshot?.RootType is not { } root)
        {
            yield break;
        }

        foreach (var option in root.Options)
        {
            if (!option.IsNested)
            {
                yield return new(domain, option.Name);
                continue;
            }

            var nested = snapshot.Types.FirstOrDefault(type => type.Name == option.Type);
            if (nested is null)
            {
                continue;
            }

            foreach (var leaf in nested.Options)
            {
                yield return domain == OptionDomain.Pinyin && option.Name == "Fuzzy"
                    ? new(OptionDomain.Fuzzy, leaf.Name)
                    : new(domain, option.Name + "/" + leaf.Name);
            }
        }
    }

    private static WorkspaceOption? BindTo(SettingsWorkspace workspace, SettingsTarget target, string path)
    {
        var snapshot = workspace.SnapshotFor(target);
        if (snapshot is null || workspace.DraftFor(target) is null)
        {
            return null;
        }

        int separator = path.IndexOf('/', StringComparison.Ordinal);
        if (separator < 0)
        {
            var option = snapshot.FindRootOption(path);
            return option is null ? null : new(workspace, target, option, path, null);
        }

        var parent = snapshot.FindRootOption(path[..separator]);
        if (parent is null || !parent.IsNested)
        {
            return null;
        }

        var type = snapshot.Types.FirstOrDefault(candidate => candidate.Name == parent.Type);
        var leaf = path[(separator + 1)..];
        var child = type?.Options.FirstOrDefault(candidate => candidate.Name == leaf);
        return child is null ? null : new(workspace, target, child, path, parent.Type);
    }

    /// <summary>Reads the effective value. Observe the workspace's HasChanges notification to refresh.</summary>
    public SettingsValue Value
    {
        get
        {
            var draft = _workspace.DraftFor(_target)!;
            return _nestedType is null
                ? draft.Effective(Description.Name)
                : draft.EffectiveNested(_workspace.SnapshotFor(_target)!, _nestedType, Description.Name);
        }
    }

    public bool HasChanges => _workspace.DraftFor(_target)!.PendingPaths.Contains(_path, StringComparer.Ordinal);

    /// <summary>Edits the sole workspace draft. Returns false if the workspace cannot edit now.</summary>
    public bool TrySet(SettingsValue value) =>
        _nestedType is null
            ? _workspace.TrySet(_target, Description.Name, value)
            : _workspace.TrySetNested(_target, _nestedType, Description.Name, value);
}
