using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace Fusion.Settings.Backup;

internal sealed record DictionaryNote(string Name, bool Enabled, string? Version);
internal sealed record FileNote(string Path, int Size, string Sha256, DateTimeOffset Modified);
internal sealed record Description(int Format, string Fusion, DateTimeOffset Created,
    FileNote[] Files, DictionaryNote[] Dictionaries);

internal sealed class BackupLimitException : IOException;
internal sealed class DamagedFileException(string kind) : IOException
{
    internal string Kind { get; } = kind;
}

internal sealed class PersonalArchive
{
    // Bound the in-memory preview even on malicious input. Leave room for large learned
    // models, hundreds of optional phrase sets and their markers, and the JSON index.
    internal const int FileLimit = 32 * 1024 * 1024;
    internal const int TotalLimit = 96 * 1024 * 1024;
    internal const int CountLimit = 1024;
    private const int IndexLimit = 2 * 1024 * 1024;
    private const string Index = "fusion.json";
    internal const string NewerMessage = "备份来自较新的 Fusion，请先更新输入法。";
    private static readonly JsonSerializerOptions Json = new()
    {
        UnmappedMemberHandling = JsonUnmappedMemberHandling.Disallow,
    };

    internal Description Info { get; }
    internal IReadOnlyDictionary<string, byte[]> Files { get; }
    internal IReadOnlyDictionary<string, int?> Counts { get; }

    private PersonalArchive(Description info, Dictionary<string, byte[]> files, bool undo)
    {
        Info = info;
        Files = files;
        // The automatic pre-image must be able to undo repairs of damaged data.
        Counts = files.ToDictionary(pair => pair.Key, pair => undo ? null : CheckFile(pair.Key, pair.Value));
    }

    private static int? CheckFile(string name, byte[] bytes)
    {
        try { return PersonalFiles.Check(name, bytes); }
        catch (Exception error) when (error is InvalidDataException or System.Text.DecoderFallbackException)
        {
            throw new DamagedFileException(name switch
            {
                PersonalFiles.Dictionary => "个人词库",
                PersonalFiles.History => "学习历史",
                PersonalFiles.English => "英文学习记录",
                PersonalFiles.Custom => "自定义短语",
                PersonalFiles.Quick => "快捷短语",
                _ when name.StartsWith(PersonalFiles.Sets, StringComparison.Ordinal) => "快捷短语",
                _ when name.StartsWith("punctuation/", StringComparison.Ordinal) => "标点表",
                _ => "设置",
            });
        }
    }

    internal static FileStream OpenLive(string path) =>
        new(path, FileMode.Open, FileAccess.Read, FileShare.Read | FileShare.Delete);

    internal static PersonalArchive Capture(string root, string version, DictionaryNote[] dictionaries,
        bool undo = false, string? snapshot = null)
    {
        var files = new Dictionary<string, byte[]>(StringComparer.OrdinalIgnoreCase);
        var notes = new List<FileNote>();
        int budget = TotalLimit;
        foreach (string name in PersonalFiles.Names(root, snapshot))
        {
            if (files.Count >= CountLimit)
                throw new BackupLimitException();
            string path = PersonalFiles.Source(root, name, snapshot);
            using var input = snapshot != null ? OpenLive(path) : File.OpenRead(path);
            if (input.Length > Math.Min(budget, FileLimit))
                throw new BackupLimitException();
            byte[] data = ReadBytes(input, input.Length, Math.Min(budget, FileLimit));
            budget -= data.Length;
            files.Add(name, data);
            notes.Add(new(name, data.Length, Digest(data), File.GetLastWriteTimeUtc(path)));
        }
        var info = new Description(1, version, DateTimeOffset.UtcNow, notes.ToArray(), dictionaries);
        Validate(info, version);
        return new(info, files, undo);
    }

    private static string Digest(byte[] data) => Convert.ToHexString(SHA256.HashData(data));

    private static Version Product(string text)
    {
        if (string.IsNullOrEmpty(text) || text.Length > 100 ||
            text.Any(c => !char.IsAsciiLetterOrDigit(c) && c is not ('.' or '+' or '-')) ||
            !Version.TryParse(text.Split('+')[0], out var version) || version.Build < 0)
            throw new InvalidDataException();
        return version;
    }

    private static void Validate(Description info, string current, bool undo = false)
    {
        if (info.Format != 1 || info.Created == default || info.Files is not { Length: <= CountLimit } ||
            info.Dictionaries is not { Length: <= CountLimit })
            throw new InvalidDataException();
        if (!undo && Product(info.Fusion) > Product(current))
            throw new NotSupportedException(NewerMessage);
        var names = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var item in info.Dictionaries)
            if (item == null || !PersonalFiles.SafeName(item.Name) || !names.Add(item.Name) ||
                item.Version != null && (item.Version.Length > 100 || item.Version.Length == 0 ||
                    item.Version.Any(c => !char.IsAsciiLetterOrDigit(c) && c is not ('.' or '-' or '+'))))
                throw new InvalidDataException();
    }

    internal void Save(string destination, bool replace = false, Action<Stream>? write = null)
    {
        // Only the Save As dialog authorizes replacing a destination. Flush before publication.
        string temp = Path.Combine(Path.GetDirectoryName(destination)!, Guid.NewGuid().ToString("N") + ".tmp");
        using (var output = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
        {
            try
            {
                (write ?? Write)(output);
                output.Flush(true);
            }
            catch
            {
                output.Dispose();
                File.Delete(temp);
                throw;
            }
        }
        try { File.Move(temp, destination, replace); }
        finally { File.Delete(temp); }
    }

    internal void Write(Stream output)
    {
        using var zip = new ZipArchive(output, ZipArchiveMode.Create, true);
        byte[] description = JsonSerializer.SerializeToUtf8Bytes(Info, Json);
        if (description.Length > IndexLimit)
            throw new BackupLimitException();
        using (var index = zip.CreateEntry(Index).Open())
            index.Write(description);
        foreach (var pair in Files)
        {
            using var file = zip.CreateEntry(pair.Key, CompressionLevel.Fastest).Open();
            file.Write(pair.Value);
        }
    }

    internal static PersonalArchive Read(Stream input, string current, bool undo = false)
    {
        // Our writer never needs ZIP64. Bound the compressed input as well as expanded data.
        if (!input.CanSeek || input.Length > TotalLimit + 2 * IndexLimit)
            throw new InvalidDataException();
        // Settings writes a single disk, no comment. Reject inflated central directories
        // before ZipArchive allocates an object per entry (including unlisted entries).
        Span<byte> end = stackalloc byte[22];
        if (input.Length < end.Length)
            throw new InvalidDataException();
        input.Position = input.Length - end.Length;
        input.ReadExactly(end);
        if (!end.StartsWith("PK\u0005\u0006"u8) || BinaryPrimitives.ReadUInt32LittleEndian(end[4..]) != 0 ||
            BinaryPrimitives.ReadUInt16LittleEndian(end[10..]) > CountLimit + 1 ||
            BinaryPrimitives.ReadUInt32LittleEndian(end[12..]) > IndexLimit ||
            BinaryPrimitives.ReadUInt16LittleEndian(end[20..]) != 0)
            throw new InvalidDataException();
        input.Position = 0;
        using var zip = new ZipArchive(input, ZipArchiveMode.Read, true);
        if (zip.Entries.Count > CountLimit + 1 || zip.GetEntry(Index) is not { } index)
            throw new InvalidDataException();
        using var stream = index.Open();
        var info = JsonSerializer.Deserialize<Description>(ReadBytes(stream, index.Length, IndexLimit), Json)
            ?? throw new InvalidDataException();
        Validate(info, current, undo);
        if (info.Files.Length + 1 != zip.Entries.Count)
            throw new InvalidDataException();

        int budget = TotalLimit;
        var files = new Dictionary<string, byte[]>(StringComparer.OrdinalIgnoreCase);
        foreach (var note in info.Files)
        {
            if (note == null || note.Modified == default || string.IsNullOrEmpty(note.Path))
                throw new InvalidDataException();
            string name = PersonalFiles.Resolve(note.Path).Relative;
            if (files.ContainsKey(name) || zip.GetEntry(name) is not { } entry || entry.Length != note.Size)
                throw new InvalidDataException();
            using var payload = entry.Open();
            byte[] bytes = ReadBytes(payload, note.Size, Math.Min(FileLimit, budget));
            if (Digest(bytes) != note.Sha256)
                throw new InvalidDataException();
            budget -= bytes.Length;
            files.Add(name, bytes);
        }
        // A one-to-one lookup plus the count above excludes duplicates and unlisted paths.
        return new(info, files, undo);
    }

    private static byte[] ReadBytes(Stream input, long size, int limit)
    {
        if (size < 0 || size > limit)
            throw new InvalidDataException();
        byte[] bytes = new byte[size];
        input.ReadExactly(bytes);
        if (input.ReadByte() != -1)
            throw new InvalidDataException();
        return bytes;
    }
}
