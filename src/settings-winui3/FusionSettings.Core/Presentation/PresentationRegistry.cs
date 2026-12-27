using System;
using System.Collections.Generic;
using System.Linq;

namespace Fusion.Settings.Presentation;

public enum OptionDomain { Pinyin, Fuzzy, Global, Presentation, Punctuation }

/// <summary>Identifies a schema option within the configuration that owns it.</summary>
public readonly record struct PresentedOptionKey(OptionDomain Domain, string Name);

public enum OptionDisplayForm { Normal, PresetCheckbox, SecondLevelPage, StatusOnly }

public sealed record SecondaryPlacement(string Page, string Section, int Order, string? Help = null);

/// <summary>Disables a row when the named controller has the given stored value.</summary>
public sealed record OptionDependency(PresentedOptionKey Controller, string DisabledValue, string Reason);

public sealed record PrimaryOptionPlacement(PresentedOptionKey Key, Placement Primary,
    OptionDisplayForm Form = OptionDisplayForm.Normal, OptionDependency? Dependency = null);

public sealed record SecondaryOptionPlacement(PresentedOptionKey Key, SecondaryPlacement Placement);

public sealed record OptionPresentation(PresentedOptionKey Key, Placement Primary,
    IReadOnlyList<SecondaryPlacement> Secondary, OptionDisplayForm Form, OptionDependency? Dependency);

/// <summary>Builds one index for placements and rejects invalid or ambiguous registrations.</summary>
public sealed class PresentationRegistry
{
    private readonly Dictionary<PresentedOptionKey, OptionPresentation> _options = new();

    /// <exception cref="ArgumentException">A placement refers to an unknown entry or option,
    /// has multiple primary placements, or exceeds the two secondary placements.</exception>
    public PresentationRegistry(IEnumerable<string> entries, IEnumerable<PrimaryOptionPlacement> primary,
        IEnumerable<SecondaryOptionPlacement>? secondary = null)
    {
        var knownEntries = entries.ToHashSet(StringComparer.Ordinal);
        var secondaryByOption = (secondary ?? Array.Empty<SecondaryOptionPlacement>()).ToLookup(row => row.Key);
        foreach (var row in primary)
        {
            var alternatives = secondaryByOption[row.Key].Select(other => other.Placement).ToArray();
            if (!knownEntries.Contains(row.Primary.Page) ||
                alternatives.Length > 2 || alternatives.Any(other => !knownEntries.Contains(other.Page)))
            {
                throw new ArgumentException($"Invalid entries for {row.Key}.");
            }

            if (!_options.TryAdd(row.Key,
                    new(row.Key, row.Primary, Array.AsReadOnly(alternatives), row.Form, row.Dependency)))
            {
                throw new ArgumentException($"Multiple primary placements for {row.Key}.");
            }
        }

        foreach (var group in secondaryByOption)
        {
            if (!_options.ContainsKey(group.Key))
            {
                throw new ArgumentException($"No primary placement for {group.Key}.");
            }
        }

        foreach (var option in _options.Values)
        {
            if (option.Dependency is { } rule && !_options.ContainsKey(rule.Controller))
            {
                throw new ArgumentException($"Unknown dependency for {option.Key}: {rule.Controller}.");
            }
        }
    }

    public IEnumerable<OptionPresentation> Options => _options.Values;

    public OptionPresentation? Find(PresentedOptionKey key) => _options.GetValueOrDefault(key);
}
