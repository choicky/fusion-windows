using System;
using System.IO;
using System.Linq;

namespace Fusion.Settings.Dictionaries;

/// <summary>Counts entries from the packaged English lexicon used by the Pinyin addon.</summary>
public static class EnglishLexicon
{
    public const string PackagePath = "data/fcitx5/pinyin/english_lexicon.tsv";

    public static int CountEntries(string path) =>
        File.ReadLines(path).Count(line => !string.IsNullOrWhiteSpace(line) &&
            !line.StartsWith('#'));
}
