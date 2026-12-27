using System;
using System.Buffers;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;

namespace Fusion.Settings.Backup;

[Flags]
internal enum Groups { Settings = 1, Words = 2, Both = Settings | Words }

internal static class PersonalFiles
{
    private const string Config = "config/fcitx5/";
    internal const string Sets = "data/quickphrase.d/";
    internal const string Dictionary = "pinyin/user.dict";
    internal const string History = "pinyin/user.history";
    internal const string English = "pinyin/mixed_english_user.tsv";
    internal const string Custom = "pinyin/customphrase";
    internal const string Quick = "data/QuickPhrase.mb";

    private static readonly string[] Settings =
    [
        Config + "config", Config + "profile", Config + "conf/pinyin.conf",
        Config + "conf/punctuation.conf", Config + "conf/candidate-presentation.conf",
        Config + "conf/fusion-application-state.conf", Config + "conf/chttrans.conf",
    ];
    internal static readonly string[] Learned = [Dictionary, History, English];
    private static readonly string[] Words =
        [.. Learned, Custom, Quick, "punctuation/punc.mb.zh_CN"];

    private static readonly UTF8Encoding Strict = new(false, true);
    private static readonly SearchValues<char> Invalid = SearchValues.Create("<>:\"/\\|?*");

    internal static bool SafeName(string? name)
    {
        if (string.IsNullOrWhiteSpace(name) || name.Length > 240 || name.AsSpan().IndexOfAny(Invalid) >= 0 ||
            name.Any(char.IsControl) || name.EndsWith('.') || name.EndsWith(' '))
            return false;
        string stem = name.Split('.')[0].TrimEnd().ToUpperInvariant();
        return stem is not ("CON" or "NUL" or "PRN" or "AUX" or "CONIN$" or "CONOUT$") &&
            !(stem.Length == 4 && (stem.StartsWith("COM", StringComparison.Ordinal) ||
              stem.StartsWith("LPT", StringComparison.Ordinal)) && "0123456789¹²³".Contains(stem[3]));
    }

    private static bool SetFile(string leaf) =>
        leaf.EndsWith(".mb", StringComparison.Ordinal) || leaf.EndsWith(".mb.disable", StringComparison.Ordinal);

    // Never pass an archive path to extraction or use a prefix test on an absolute path.
    internal static (Groups Group, string Relative) Resolve(string name)
    {
        foreach (string known in Settings)
            if (name == known)
                return (Groups.Settings, known);
        foreach (string known in Words)
            if (name == known)
                return (Groups.Words, known);
        if (name != null && name.StartsWith(Sets, StringComparison.Ordinal))
        {
            string leaf = name[Sets.Length..];
            if (SetFile(leaf) && SafeName(leaf) && !leaf.StartsWith('.') && !leaf.Contains('~'))
                return (Groups.Words, Sets + leaf);
        }
        throw new InvalidDataException();
    }

    internal static string Target(string root, string name) => CheckedPath(root, Resolve(name).Relative);

    internal static string CheckedPath(string root, string relative)
    {
        string path = root;
        CheckLink(root);
        foreach (string segment in relative.Split('/'))
        {
            path = Path.Combine(path, segment);
            CheckLink(path);
        }
        return path;
    }

    private static void CheckLink(string path)
    {
        try
        {
            if ((File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0)
                throw new InvalidDataException();
        }
        catch (FileNotFoundException) { }
        catch (DirectoryNotFoundException) { }
    }

    internal static string Source(string root, string name, string? snapshot) =>
        snapshot != null && Learned.Contains(name)
            ? CheckedPath(snapshot, Path.GetFileName(name)) : Target(root, name);

    internal static IEnumerable<string> Names(string root, string? snapshot = null)
    {
        foreach (var name in Settings.Concat(Words))
            if (Exists(Source(root, name, snapshot)))
                yield return name;
        string sets = CheckedPath(root, Sets.TrimEnd('/'));
        using var files = Enumerate(sets);
        while (files.MoveNext())
        {
            string leaf = Path.GetFileName(files.Current);
            if (SetFile(leaf) && Exists(Target(root, Sets + leaf)))
                yield return Sets + leaf;
        }
    }

    private static IEnumerator<string> Enumerate(string folder)
    {
        try { return Directory.EnumerateFiles(folder).GetEnumerator(); }
        catch (DirectoryNotFoundException) { return Enumerable.Empty<string>().GetEnumerator(); }
    }

    // File.Exists silently treats access failures as absence. Never omit an unreadable file.
    internal static bool Exists(string path)
    {
        try
        {
            if ((File.GetAttributes(path) & (FileAttributes.Directory | FileAttributes.ReparsePoint)) != 0)
                throw new InvalidDataException();
            return true;
        }
        catch (FileNotFoundException) { return false; }
        catch (DirectoryNotFoundException) { return false; }
    }

    // The pinned LibIME writers use big-endian magic/version. Do not decode learned words.
    internal static int? Check(string name, byte[] data)
    {
        if (name is Dictionary or History)
        {
            ReadOnlySpan<byte> header = name == Dictionary
                ? [0, 15, 198, 19, 0, 0, 0, 2] : [0, 15, 195, 21, 0, 0, 0, 4];
            if (data.Length <= header.Length || !data.AsSpan().StartsWith(header))
                throw new InvalidDataException();
            return null;
        }
        if (data.AsSpan().Contains((byte)0))
            throw new InvalidDataException();
        _ = Strict.GetCharCount(data);
        bool quick = name == Quick || name.StartsWith(Sets, StringComparison.Ordinal) &&
            name.EndsWith(".mb", StringComparison.Ordinal);
        if (name is not (English or Custom) && !quick)
            return null;
        using var reader = new StreamReader(new MemoryStream(data), Strict, false);
        if (name == English && reader.ReadLine() != "#schema=1")
            throw new InvalidDataException();
        int count = 0;
        while (reader.ReadLine() is { } line)
        {
            if (string.IsNullOrWhiteSpace(line) || (name == English && line.StartsWith('#')))
                continue;
            // Legacy custom phrases can span literal lines. Don't claim a count in that case.
            if (name == Custom && (line.IndexOf('=') < 1 || line.EndsWith('=') || line.StartsWith('#')))
                return null;
            count++;
        }
        return count;
    }
}
