using System.Collections.Generic;

namespace Fusion.Settings.Model;

public sealed record CustomPhraseRow(string Key, int Order, string Value, bool Enabled);

public sealed record CustomPhraseSnapshot(string Revision, IReadOnlyList<CustomPhraseRow> Rows, bool Noncanonical);
