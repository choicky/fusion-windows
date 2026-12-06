using System.Collections.Generic;

namespace Fusion.Settings.Model;

/// <summary>One QuickPhrase record: the keyword the user types and what it expands to.</summary>
public sealed record QuickPhraseEntry(string Keyword, string Phrase);

/// <summary>
/// One set as the engine sees it. <see cref="Name"/> is "QuickPhrase" for the main file or
/// the file stem of a <c>quickphrase.d</c> set. The main set has no upstream disable marker,
/// so it is never toggleable.
/// </summary>
public sealed record QuickPhraseSet(string Name, bool UserCopy, bool Installed, bool Enabled,
                                     bool Toggleable, int Entries);

public sealed record QuickPhraseSetList(IReadOnlyList<QuickPhraseSet> Sets);

/// <summary>
/// The effective content of one set. <see cref="SkippedLines"/> counts the lines the engine
/// would drop, <see cref="Noncanonical"/> says only the formatting differs from the writer's
/// canonical form, and <see cref="UserCopy"/> says the user's own file is what the engine
/// reads (so a save replaces it and a restore backs it up).
/// </summary>
public sealed record QuickPhraseSnapshot(string Revision, IReadOnlyList<QuickPhraseEntry> Entries,
                                         int SkippedLines, bool Noncanonical, bool UserCopy);
