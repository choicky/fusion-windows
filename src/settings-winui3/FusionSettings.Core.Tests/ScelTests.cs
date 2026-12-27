using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Fusion.Settings.Client;
using Fusion.Settings.Dictionaries;
using Fusion.Settings.Model;

namespace Fusion.Settings.Tests;

internal static class ScelTests
{
    private const string Name = "转换测试";
    private const string Word = "叭巴叭巴叭巴";
    private const int Table = 0x1540;

    public static async Task RunAsync(string endpoint, string profile, string package, string lookup)
    {
        Harness.Section("SCEL: pinned converter and isolated Host import");
        var client = new SettingsClient(endpoint, TimeSpan.FromSeconds(60));
        var root = Directory.CreateDirectory(Path.Combine(profile, "转换输入")).FullName;
        var file = Path.Combine(root, Name + ".scel");
        var cache = Path.Combine(root, "暂存");
        var valid = Generate();
        File.WriteAllBytes(file, valid);
        var direct = await client.ImportDictionaryAsync(file, false, true, default);
        Harness.Check(direct.Status == SettingsStatus.Unsupported && direct.Error.Contains("Settings"),
            "direct Host SCEL request still refused with Settings guidance");

        async Task Accept(string label, byte[] bytes, int count, bool replace)
        {
            File.WriteAllBytes(file, bytes);
            using (var conversion = new ScelConversion(package, cache))
            {
                var status = await conversion.ConvertAsync(file, default);
                Harness.Check(status == ScelStatus.Converted && Path.GetFileName(conversion.TextPath) == Name + ".txt",
                    label + ": Chinese path and same stem");
                if (conversion.TextPath is not { } path)
                    return;
                var lines = File.ReadAllLines(path);
                Harness.Check(lines.Length == count && lines[0].StartsWith(Word + "\t", StringComparison.Ordinal),
                    label + ": only usable records");
                File.Delete(file);
                var result = await client.ImportDictionaryAsync(path, false, true, default);
                if (replace)
                {
                    Harness.Check(result.Status == SettingsStatus.Exists, label + ": name conflict");
                    result = await client.ImportDictionaryAsync(path, true, true, default);
                }
                Harness.Check(result.IsOk && result.Value!.Entry.Name == Name, label + ": real import");
            }
            Harness.Check(!Directory.EnumerateFileSystemEntries(cache).Any(), label + ": clean");
        }

        await Accept("header 44 own table single", valid, 1, false);
        using (var probe = Process.Start(new ProcessStartInfo(lookup, "scel-lookup")
               { UseShellExecute = false, CreateNoWindow = true })!)
        {
            await probe.WaitForExitAsync();
            Harness.Check(probe.ExitCode == 0, "imported word found through isolated Host");
        }

        string installed = Directory.EnumerateFiles(profile, Name + ".dict", SearchOption.AllDirectories).Single();
        async Task Unchanged(string label, byte[] before)
        {
            Harness.Check(File.ReadAllBytes(installed).SequenceEqual(before), label + ": byte-identical");
            Harness.Check(!Directory.EnumerateFileSystemEntries(cache).Any(), label + ": no private folder");
            Harness.Check((await client.ListDictionariesAsync(default)).IsOk, label + ": Host responsive");
        }
        var baseline = File.ReadAllBytes(installed);
        File.WriteAllBytes(file, Generate(0x4345, many: true));
        using (var skip = new ScelConversion(package, cache))
        {
            await skip.ConvertAsync(file, default);
            var existing = await client.ImportDictionaryAsync(skip.TextPath!, false, true, default);
            Harness.Check(existing.Status == SettingsStatus.Exists, "existing name: skip");
        }
        await Unchanged("skip", baseline);
        await Accept("header 45 default table many replace", Generate(0x4345, many: true), 2, true);
        Harness.Check(!File.ReadAllBytes(installed).SequenceEqual(baseline), "replace changes installed bytes");
        await Accept("header d2 mixed invalid index replace", Generate(0x6dd2, invalid: true), 1, true);

        async Task Refuse(string label, byte[] bytes, ScelStatus expected = ScelStatus.Failed,
            ScelConversion? test = null, bool replace = false)
        {
            var before = File.ReadAllBytes(installed);
            string source = replace ? file : Path.Combine(root, "新词库.scel");
            File.WriteAllBytes(source, bytes);
            using (var conversion = test ?? new ScelConversion(package, cache))
            {
                var result = await conversion.ConvertAsync(source, new CancellationToken(expected == ScelStatus.Cancelled));
                Harness.Check(result == expected && conversion.TextPath is null, label + ": no importable output");
            }
            await Unchanged(label, before);
        }

        await Refuse("empty", []);
        await Refuse("bad header", [0, .. valid[1..]]);
        foreach (var cut in new[] { 10, Table + 2, valid.Length - 1 })
            await Refuse("truncated at " + cut, valid[..cut]);
        await Refuse("truncated replace", valid[..^1], replace: true);
        byte[] odd = (byte[])valid.Clone();
        odd[Table + 6] = 3;
        await Refuse("odd pinyin byte size", odd);
        byte[] offset = (byte[])valid.Clone();
        offset[0x5c] = 1;
        offset[0x62] = 1;
        await Refuse("phrase offset outside file", offset);
        byte[] size = (byte[])valid.Clone();
        size[Table + 6] = 254;
        await Refuse("oversized pinyin field", size);
        await Refuse("invalid index only", Generate(invalid: true, onlyInvalid: true));
        await Refuse("no usable word", Generate(empty: true));
        await Refuse("missing tool", valid, test: new ScelConversion(root, cache));
        await Refuse("source limit", valid, ScelStatus.LimitExceeded, new(package, cache) { SourceLimit = 4 });
        await Refuse("output limit", valid, ScelStatus.LimitExceeded, new(package, cache) { OutputLimit = 4 });
        // Enough work to exercise termination while the converter is still running.
        var longInput = Generate(copies: 50_000);
        await Refuse("time limit", longInput, ScelStatus.LimitExceeded, new(package, cache) { TimeLimit = TimeSpan.Zero });
        await Refuse("output grows past limit", longInput, ScelStatus.LimitExceeded, new(package, cache) { OutputLimit = 512 });
        await Refuse("cancel", valid, ScelStatus.Cancelled);
        foreach (bool replace in new[] { false, true })
        {
            var blocked = new ScelConversion(package, cache);
            Directory.CreateDirectory(Path.Combine(blocked.Folder, "output.tmp"));
            await Refuse("unwritable output replace=" + replace, valid, test: blocked, replace: replace);
        }

        File.WriteAllBytes(file, Generate(badReading: true));
        baseline = File.ReadAllBytes(installed);
        using (var invalid = new ScelConversion(package, cache))
        {
            await invalid.ConvertAsync(file, default);
            var result = await client.ImportDictionaryAsync(invalid.TextPath!, true, true, default);
            Harness.Check(result.Status == SettingsStatus.Invalid, "LibIME rejects all-invalid output");
        }
        await Unchanged("LibIME rejection", baseline);
        Harness.Check((await client.DeleteDictionaryAsync(Name, default)).IsOk, "remove fixture");
        var mixed = Generate(invalid: true);
        mixed[0x60] = 255; // No phrases: upstream ignores the unused offset.
        await Accept("mixed invalid index fresh", mixed, 1, false);
        Harness.Check((await client.DeleteDictionaryAsync(Name, default)).IsOk, "remove fresh fixture");
        await CheckCleanupAsync(client, package, file, cache);
    }

    private static async Task CheckCleanupAsync(SettingsClient client, string package, string file, string cache)
    {
        Harness.Section("SCEL: cleanup cannot hide conversion or import results");
        string MakeFolder(string name, bool old)
        {
            var dir = Directory.CreateDirectory(Path.Combine(cache, name));
            if (old)
                dir.CreationTimeUtc = DateTime.UtcNow.AddDays(-1);
            return dir.FullName;
        }

        string young = MakeFolder("scel-" + Guid.NewGuid().ToString("N"), false);
        string other = MakeFolder("scel-unrelated", true);
        string crash = MakeFolder("scel-" + Guid.NewGuid().ToString("N"), true);
        File.WriteAllBytes(file, Generate());
        using var active = new ScelConversion(package, cache);
        Harness.Check(await active.ConvertAsync(file, default) == ScelStatus.Converted, "live conversion");
        Harness.Check(!Directory.Exists(crash), "old crash folder removed");
        Directory.SetCreationTimeUtc(active.Folder, DateTime.UtcNow.AddDays(-1));

        foreach (var expected in new[] { ScelStatus.Converted, ScelStatus.Failed, ScelStatus.Cancelled })
        {
            var item = new ScelConversion(package, cache);
            Directory.CreateDirectory(item.Folder);
            using (File.Open(Path.Combine(item.Folder, "held"), FileMode.CreateNew, FileAccess.Write, FileShare.None))
            {
                using (item)
                {
                    File.WriteAllBytes(file, expected == ScelStatus.Failed ? [] : Generate());
                    var status = await item.ConvertAsync(file, new CancellationToken(expected == ScelStatus.Cancelled));
                    Harness.Check(status == expected, "held file preserves status " + expected);
                    if (status == ScelStatus.Converted)
                    {
                        var imported = await client.ImportDictionaryAsync(item.TextPath!, false, true, default);
                        Harness.Check(imported.IsOk, "import succeeds before locked cleanup");
                    }
                }
                Harness.Check(Directory.Exists(item.Folder), "locked folder retained " + expected);
            }
            File.WriteAllBytes(file, Generate());
            using var next = new ScelConversion(package, cache);
            Harness.Check(await next.ConvertAsync(file, default) == ScelStatus.Converted, "next file " + expected);
            Harness.Check(!Directory.Exists(item.Folder), "retry cleanup " + expected);
            var list = await client.ListDictionariesAsync(default);
            Harness.Check(list.IsOk && list.Value!.Entries.Any(e => e.Name == Name),
                "successful import still listed " + expected);
        }
        Harness.Check(File.Exists(active.TextPath), "long-running conversion retained");
        Harness.Check(Directory.Exists(young) && Directory.Exists(other), "young and unrelated folders retained");
        Harness.Check((await client.DeleteDictionaryAsync(Name, default)).IsOk, "remove held fixture");
    }

    private static byte[] Generate(ushort variant = 0x4344, bool many = false, bool invalid = false,
        bool onlyInvalid = false, bool empty = false, bool badReading = false, int copies = 1)
    {
        using var stream = new MemoryStream();
        using var writer = new BinaryWriter(stream);
        writer.Write(Table);
        writer.Write(variant);
        writer.Write((ushort)0x153);
        writer.Write(1);
        writer.Seek(0x120, SeekOrigin.Begin);
        writer.Write(empty ? 0 : copies + (invalid && !onlyInvalid ? 1 : 0));
        writer.Seek(Table, SeekOrigin.Begin);
        void Text(string value)
        {
            writer.Write((ushort)(value.Length * 2));
            writer.Write(Encoding.Unicode.GetBytes(value));
        }
        bool own = variant != 0x4345;
        writer.Write(own ? 1 : 0);
        if (own)
        {
            writer.Write((ushort)0);
            Text(badReading ? "!!!" : "ba");
        }
        void Entry(ushort index)
        {
            writer.Write((ushort)(many ? 2 : 1));
            writer.Write((ushort)12);
            for (int i = 0; i < 6; i++)
                writer.Write(index);
            Text(Word);
            writer.Write((ushort)0);
            if (many)
            {
                Text("巴叭巴叭巴叭");
                writer.Write((ushort)0);
            }
        }
        for (int i = 0; !empty && !onlyInvalid && i < copies; i++)
            Entry((ushort)(own ? 0 : 5));
        if (invalid)
            Entry(ushort.MaxValue);
        return stream.ToArray();
    }
}
