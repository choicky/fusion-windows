using System;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text;
using System.Text.Json;
using Fusion.Settings.Backup;
using static Fusion.Settings.Tests.Harness;

namespace Fusion.Settings.Tests;

internal static partial class BackupTests
{
    private const string Version = "0.5.0+1234567";
    private static readonly DictionaryNote[] Catalog = [new("offline", false, null), new("test", true, "v1")];

    internal static void Run()
    {
        SwapTests();
        Section("Personal backup format, isolation and validation");
        string root = Directory.CreateTempSubdirectory("fusion-personal-").FullName;
        try
        {
            var original = Seed(root);
            CheckEqual(15, original.Files.Count, "all listed paths, no dictionary, download or log");
            using var zip = new MemoryStream();
            original.Write(zip);
            var copy = PersonalArchive.Read(zip, Version);
            CheckSame(original, copy);
            Check(copy.Info.Dictionaries.SequenceEqual(Catalog), "dictionary metadata, including unknown version");
            Check(copy.Counts[PersonalFiles.Dictionary] == null &&
                copy.Counts[PersonalFiles.English] == 1 && copy.Counts[PersonalFiles.Custom] == 1 &&
                copy.Counts[PersonalFiles.Quick] == 1, "counts only for text records");
            Check(!Encoding.UTF8.GetString(zip.ToArray()).Contains(root), "no absolute source path");
            Throws<NotSupportedException>(() => PersonalArchive.Read(zip, "0.4.0"), "newer Fusion");
            zip.SetLength(zip.Length - 4);
            Throws<InvalidDataException>(() => PersonalArchive.Read(zip, Version), "truncated ZIP");
            foreach (string path in new[] { "../config", "data/quickphrase.d/../a.mb",
                "data/quickphrase.d/CON.mb", "data/quickphrase.d/a:b.mb", "data/quickphrase.d/x\\a.mb",
                "C:/pinyin/customphrase", "pinyin/dictionaries/foreign.dict", "/profile" })
                Throws<InvalidDataException>(() => PersonalFiles.Resolve(path), "reject foreign path");

            var info = original.Info;
            Reject(original, info with { Format = 2 }, "unsupported format");
            Reject(original, info with { Dictionaries = [new("../outside", true, null)] }, "dictionary path");
            Reject(original, info, "unlisted file", extra: "unexpected");
            Reject(original, info, "duplicate file", extra: info.Files[0].Path);
            Reject(original, info, "broken digest", corrupt: true);
            foreach (FileNote bad in new[] { info.Files[0] with { Path = "../config" },
                info.Files[0] with { Size = int.MaxValue }, info.Files[0] with { Sha256 = "" }, info.Files[1] })
                Reject(original, info with { Files = [bad, .. info.Files.Skip(1)] }, "invalid description");
            foreach (string binary in new[] { PersonalFiles.Dictionary, PersonalFiles.History })
            {
                var bytes = original.Files[binary].ToArray();
                bytes[7]++;
                Throws<InvalidDataException>(() => PersonalFiles.Check(binary, bytes), "binary version");
                bytes[7]--;
                bytes[0]++;
                Throws<InvalidDataException>(() => PersonalFiles.Check(binary, bytes), "binary magic");
            }
            Throws<InvalidDataException>(() => PersonalFiles.Check(PersonalFiles.English, "#schema=2\n"u8.ToArray()),
                "English schema");
            Throws<InvalidDataException>(() => PersonalFiles.Check(PersonalFiles.Quick, [0]), "NUL");
            Throws<DecoderFallbackException>(() => PersonalFiles.Check(PersonalFiles.Custom, [0xff]), "invalid UTF-8");
            using (var big = File.Create(Path.Combine(root, "pinyin", "user.history")))
                big.SetLength(PersonalArchive.FileLimit + 1);
            Throws<BackupLimitException>(() => PersonalArchive.Capture(root, Version, []), "oversized input");
            using var empty = new MemoryStream();
            using (var foreign = new ZipArchive(empty, ZipArchiveMode.Create, true))
                foreign.CreateEntry("readme");
            Throws<InvalidDataException>(() => PersonalArchive.Read(empty, Version), "foreign archive");
            var blank = Directory.CreateDirectory(Path.Combine(root, "blank")).FullName;
            CheckEqual(0, PersonalArchive.Capture(blank, Version, []).Files.Count, "absent optional files");
        }
        finally { Directory.Delete(root, true); }
    }

    private static void CheckSame(PersonalArchive original, PersonalArchive copy)
    {
        CheckEqual(original.Files.Count, copy.Files.Count, "same file count");
        foreach (var pair in original.Files)
            Check(copy.Files.TryGetValue(pair.Key, out var bytes) && bytes.SequenceEqual(pair.Value),
                "round trip of " + pair.Key);
    }

    private static PersonalArchive Seed(string root)
    {
        void Put(string path, byte[] bytes)
        {
            string file = Path.Combine(root, path);
            Directory.CreateDirectory(Path.GetDirectoryName(file)!);
            File.WriteAllBytes(file, bytes);
        }

        foreach (string path in new[] { "config", "profile", "conf/pinyin.conf", "conf/punctuation.conf",
            "conf/candidate-presentation.conf", "conf/fusion-application-state.conf", "conf/chttrans.conf" })
            Put("config/fcitx5/" + path, "a=b\n"u8.ToArray());
        Put(PersonalFiles.Dictionary, [0, 15, 198, 19, 0, 0, 0, 2, 1]);
        Put(PersonalFiles.History, [0, 15, 195, 21, 0, 0, 0, 4, 2]);
        Put(PersonalFiles.English, "#schema=1\nsample\t1\t2\t3\tsample\n"u8.ToArray());
        Put(PersonalFiles.Custom, "abc,1=value\n"u8.ToArray());
        Put(PersonalFiles.Quick, "abc sample\n"u8.ToArray());
        Put(PersonalFiles.Sets + "extra.mb", "def sample\n"u8.ToArray());
        Put(PersonalFiles.Sets + "builtin.mb.disable", []);
        Put("punctuation/punc.mb.zh_CN", ". 。\n"u8.ToArray());
        Put("pinyin/dictionaries/local.dict", [0]);
        Put("downloads/file", [0]);
        Put("log", [0]);
        return PersonalArchive.Capture(root, Version, Catalog);
    }

    private static void Reject(PersonalArchive archive, Description info, string message,
        string? extra = null, bool corrupt = false)
    {
        using var raw = new MemoryStream();
        using (var zip = new ZipArchive(raw, ZipArchiveMode.Create, true))
        {
            using (var index = zip.CreateEntry("fusion.json").Open())
                JsonSerializer.Serialize(index, info);
            foreach (var pair in archive.Files)
            {
                using var entry = zip.CreateEntry(pair.Key).Open();
                entry.Write(corrupt ? new byte[pair.Value.Length] : pair.Value);
            }
            if (extra != null)
                zip.CreateEntry(extra);
        }
        Throws<InvalidDataException>(() => PersonalArchive.Read(raw, Version), message);
    }
}
