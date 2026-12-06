using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using Fusion.Settings.Model;

namespace Fusion.Settings.Workspace;

/// <summary>One entry of a set: the current value and the value it was read as.</summary>
public sealed record QuickPhraseEdit(QuickPhraseEntry Value, QuickPhraseEntry? Original)
{
    public bool IsChanged => Value != Original;
}

/// <summary>
/// One set's entries held against the Host's opaque revision. File order and duplicate
/// keywords are kept exactly as the reader returned them; the Host owns the file format.
/// </summary>
public sealed class QuickPhraseDraft
{
    private readonly QuickPhraseSnapshot _baseline;
    private readonly List<QuickPhraseEdit> _edits = new();

    internal QuickPhraseDraft(QuickPhraseSnapshot baseline)
    {
        _baseline = baseline;
        Edits = _edits.AsReadOnly();
        Revert();
    }

    public ReadOnlyCollection<QuickPhraseEdit> Edits { get; }
    public bool HasChanges => !Entries().SequenceEqual(_baseline.Entries);
    public bool Noncanonical => _baseline.Noncanonical;
    public int SkippedLines => _baseline.SkippedLines;
    public bool RequiresReload { get; internal set; }
    internal string Revision => _baseline.Revision;

    internal QuickPhraseEntry[] EntriesForSave() => Entries().ToArray();

    internal void Add(QuickPhraseEntry entry) => _edits.Add(new QuickPhraseEdit(entry, null));

    internal void Set(int index, QuickPhraseEntry entry) =>
        _edits[index] = _edits[index] with { Value = entry };

    internal void Remove(int index) => _edits.RemoveAt(index);

    internal void Revert()
    {
        _edits.Clear();
        _edits.AddRange(_baseline.Entries.Select(entry => new QuickPhraseEdit(entry, entry)));
    }

    /// <summary>
    /// Whether a reread shows exactly the saved entries. Order matters: the file is written
    /// and read back in order, so a difference means the save did not land as submitted.
    /// </summary>
    internal static bool SameEntries(IEnumerable<QuickPhraseEntry> first,
                                     IEnumerable<QuickPhraseEntry> second) =>
        first.SequenceEqual(second);

    private IEnumerable<QuickPhraseEntry> Entries() => _edits.Select(edit => edit.Value);
}
