using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using Fusion.Settings.Model;

namespace Fusion.Settings.Workspace;

public sealed record CustomPhraseEdit(CustomPhraseRow Value, CustomPhraseRow? Original)
{
    public bool IsChanged => Value != Original;
}

/// <summary>One structured draft against an opaque Host revision.</summary>
public sealed class CustomPhraseDraft
{
    private readonly CustomPhraseSnapshot _baseline;
    private readonly List<CustomPhraseEdit> _edits = new();

    internal CustomPhraseDraft(CustomPhraseSnapshot baseline)
    {
        _baseline = baseline;
        Edits = _edits.AsReadOnly();
        Revert();
    }

    public ReadOnlyCollection<CustomPhraseEdit> Edits { get; }
    public bool HasChanges => !_edits.Select(row => row.Value).SequenceEqual(_baseline.Rows);
    public bool Noncanonical => _baseline.Noncanonical;
    public bool RequiresReload { get; internal set; }
    internal string Revision => _baseline.Revision;

    internal CustomPhraseRow[] RowsForSave() => _edits.Select(row => row.Value).ToArray();

    internal void Add(CustomPhraseRow row) => _edits.Add(new CustomPhraseEdit(row, null));

    internal void Set(int index, CustomPhraseRow row) =>
        _edits[index] = _edits[index] with { Value = row };

    internal void Remove(int index) => _edits.RemoveAt(index);

    internal void Revert()
    {
        _edits.Clear();
        _edits.AddRange(_baseline.Rows.Select(row => new CustomPhraseEdit(row, row)));
    }

    internal static bool SameRows(IEnumerable<CustomPhraseRow> first, IEnumerable<CustomPhraseRow> second) =>
        InPinyinOrder(first).SequenceEqual(InPinyinOrder(second));

    private static IOrderedEnumerable<CustomPhraseRow> InPinyinOrder(IEnumerable<CustomPhraseRow> rows) =>
        rows.OrderBy(row => row.Key, System.StringComparer.Ordinal)
            .ThenBy(row => row.Enabled ? row.Order : -row.Order);
}
