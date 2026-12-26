using System;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Security.Cryptography;

namespace Fusion.Settings.Backup;

// A write-ahead undo record. Before the first rename it identifies a complete, immutable
// pre-image and the selected groups. Replaying that image is idempotent, even after a crash
// during rollback. Only a verified restart retires the record.
internal sealed class RestoreJournal(string root, string folder, string version, Action<string>? checkpoint = null)
{
    private const string Pending = "restore.pending";
    private const string Prefix = "Fusion-auto-";
    private string Record => PersonalFiles.CheckedPath(folder, Pending);
    internal bool HasPending => IsPending(folder);
    internal static bool IsPending(string directory) =>
        PersonalFiles.Exists(PersonalFiles.CheckedPath(directory, Pending));

    internal string Begin(PersonalArchive before, Groups groups, out string hash)
    {
        if (HasPending || groups is not (Groups.Settings or Groups.Words or Groups.Both))
            throw new InvalidOperationException();
        Directory.CreateDirectory(folder);
        string name = Prefix + Guid.NewGuid().ToString("N") + ".zip";
        string path = Path.Combine(folder, name);
        before.Save(path);
        checkpoint?.Invoke("automatic backup");
        using var input = File.OpenRead(path);
        hash = Convert.ToHexString(SHA256.HashData(input));
        _ = PersonalArchive.Read(input, version, undo: true);
        Prune(folder, name);
        string temp = path + ".tmp";
        using (var file = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
        {
            using var writer = new BinaryWriter(file);
            writer.Write((byte)groups);
            writer.Write(name);
            writer.Write(hash);
            writer.Flush();
            file.Flush(true);
        }
        File.Move(temp, Record);
        checkpoint?.Invoke("publish undo record");
        return path;
    }

    private static bool Automatic(string name) =>
        name.StartsWith(Prefix, StringComparison.Ordinal) && name.EndsWith(".zip", StringComparison.Ordinal) &&
        name.Length == Prefix.Length + 36 && Guid.TryParseExact(name.AsSpan(Prefix.Length, 32), "N", out _);

    private static void Prune(string folder, string newest)
    {
        // Only our exact automatic names. Do not descend into quickphrase or touch manual ZIPs.
        foreach (var old in new DirectoryInfo(folder).EnumerateFiles()
            .Where(file => Automatic(file.Name) && file.Name != newest)
            .OrderByDescending(file => file.LastWriteTimeUtc).Skip(2))
        {
            if ((old.Attributes & FileAttributes.ReparsePoint) == 0)
                old.Delete();
        }
    }

    // Only a fully swapped image whose start timed out may be kept. Never offer
    // this choice halfway through either direction. The first byte also holds the group mask.
    private const byte MayKeep = 0x80;

    internal bool CanKeep()
    {
        if (!HasPending)
            return false;
        using var file = File.OpenRead(Record);
        int value = file.ReadByte();
        return value > MayKeep && value <= MayKeep + (byte)Groups.Both;
    }

    internal void MarkUnknown(Groups groups)
    {
        using var file = File.Open(Record, FileMode.Open, FileAccess.Write, FileShare.None);
        file.WriteByte((byte)(MayKeep | (byte)groups));
        file.Flush(true);
    }

    internal void Undo()
    {
        using var file = File.Open(Record, FileMode.Open, FileAccess.ReadWrite, FileShare.None);
        if (file.Length > 256)
            throw new InvalidDataException();
        using var reader = new BinaryReader(file);
        var groups = (Groups)(reader.ReadByte() & ~MayKeep);
        string name = reader.ReadString();
        string hash = reader.ReadString();
        if (!Automatic(name) || groups is not (Groups.Settings or Groups.Words or Groups.Both))
            throw new InvalidDataException();
        using var input = File.OpenRead(PersonalFiles.CheckedPath(folder, name));
        if (Convert.ToHexString(SHA256.HashData(input)) != hash)
            throw new InvalidDataException();
        var image = PersonalArchive.Read(input, version, undo: true);
        file.Position = 0;
        file.WriteByte((byte)groups);
        file.Flush(true);
        file.Dispose();
        Replace(image, groups);
    }

    internal void Complete() => File.Delete(Record);

    internal void Replace(PersonalArchive image, Groups groups)
    {
        // Stage on the same volume, outside the directories scanned by the engine.
        Directory.CreateDirectory(root);
        // Use the recorded ID so a kill between renames leaves no orphaned word files.
        string name;
        using (var record = new BinaryReader(File.OpenRead(Record)))
        {
            _ = record.ReadByte();
            name = record.ReadString();
        }
        if (!Automatic(name))
            throw new InvalidDataException();
        string stage = PersonalFiles.CheckedPath(root, string.Concat(".fusion-restore-", name.AsSpan(Prefix.Length, 32)));
        Directory.CreateDirectory(stage);
        ClearSlots(stage);
        try
        {
            var paths = PersonalFiles.Names(root).Concat(image.Files.Keys)
                .Distinct(StringComparer.OrdinalIgnoreCase)
                .Where(name => (PersonalFiles.Resolve(name).Group & groups) != 0).ToArray();
            string Slot(int index) => Path.Combine(stage, index.ToString(CultureInfo.InvariantCulture));
            for (int index = 0; index < paths.Length; index++)
            {
                if (!image.Files.TryGetValue(paths[index], out var bytes))
                    continue;
                using var output = new FileStream(Slot(index), FileMode.CreateNew, FileAccess.Write, FileShare.None);
                output.Write(bytes);
                output.Flush(true);
                checkpoint?.Invoke("stage");
            }
            for (int index = 0; index < paths.Length; index++)
            {
                string target = PersonalFiles.Target(root, paths[index]);
                if (image.Files.ContainsKey(paths[index]))
                {
                    Directory.CreateDirectory(Path.GetDirectoryName(target)!);
                    File.Move(Slot(index), target, true);
                }
                else
                {
                    // Not in the selected image: replace the entire group, including removals.
                    File.Move(target, Slot(index));
                }
                checkpoint?.Invoke("rename");
            }
        }
        finally
        {
            // Only numbered files in this invocation's private directory.
            ClearSlots(stage);
            Directory.Delete(stage);
        }
    }

    private static void ClearSlots(string stage)
    {
        foreach (var path in Directory.EnumerateFiles(stage))
        {
            if (!int.TryParse(Path.GetFileName(path), NumberStyles.None, CultureInfo.InvariantCulture,
                    out int index) || index >= 2 * PersonalArchive.CountLimit || !PersonalFiles.Exists(path))
                throw new InvalidDataException();
            File.Delete(path);
        }
    }
}
