using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text.Json;
using Fusion.Settings.Dictionaries;

namespace Fusion.Settings.Tests;

internal static class DictionaryCatalogConformance
{
    private const string FixtureSha256 = "adc4d1cf7322c5704d369a109a974174813e6859b8836f5879ab4047c350238e";

    public static void Run(string scratch)
    {
        Harness.Section("dictionary v4 shared conformance");
        byte[] bytes = File.ReadAllBytes(Path.Combine(AppContext.BaseDirectory, "TestData",
            "dictionary-v4-conformance-fixtures.json"));
        string digest = Convert.ToHexStringLower(SHA256.HashData(bytes));
        Harness.CheckEqual(FixtureSha256, digest, "published dictionary-v2.0.0 fixture SHA-256");
        if (digest != FixtureSha256)
            return;

        using var fixture = JsonDocument.Parse(bytes);
        var root = fixture.RootElement;
        string path = Path.Combine(scratch, "conformance-index.json");
        var windows = new Version(0, 3, 0);
        var counts = new Dictionary<string, (int Passed, int Total)>();

        void Check(string outcome, string id, bool passes, string? detail)
        {
            var count = counts.GetValueOrDefault(outcome);
            counts[outcome] = (count.Passed + (passes ? 1 : 0), count.Total + 1);
            Harness.Check(passes, detail is null ? id : $"{id}: {detail}");
        }

        foreach (var test in root.GetProperty("catalog_cases").EnumerateArray())
        {
            var expected = test.GetProperty("expect");
            var status = !expected.GetProperty("structure").GetBoolean() ? CatalogError.Invalid :
                !expected.GetProperty("semantics").GetBoolean() ? CatalogError.InvalidSemantics : CatalogError.None;
            File.WriteAllText(path, test.GetProperty("index").GetRawText());
            var result = DictionaryCatalog.Load(path, windows);
            var ids = expected.GetProperty("visible_ids");
            bool matchingIds = ids.ValueKind == JsonValueKind.Null ? result.Entries.Count == 0 :
                result.Entries.Select(entry => entry.Id).SequenceEqual(ids.EnumerateArray().Select(id => id.GetString()));
            string outcome = status switch
            {
                CatalogError.Invalid => "structural rejection",
                CatalogError.InvalidSemantics => "semantic rejection",
                _ => "accepted catalog and visible IDs",
            };
            Check(outcome, test.GetProperty("id").GetString()!, result.Error == status && matchingIds,
                $"expected {status} and {ids.GetRawText()}, got {result.Error}, [{string.Join(", ", result.Entries.Select(entry => entry.Id))}] ({result.Detail})");
        }

        var hash = root.GetProperty("index_hash");
        File.WriteAllText(path, hash.GetProperty("index_json").GetString()!);
        foreach (var test in hash.GetProperty("cases").EnumerateArray())
        {
            var status = test.GetProperty("accept").GetBoolean() ? CatalogError.None : CatalogError.HashMismatch;
            var result = DictionaryCatalog.Load(path, windows, test.GetProperty("sha256").GetString()!);
            Check("index SHA-256", test.GetProperty("id").GetString()!,
                result.Error == status && (status == CatalogError.None || result.Entries.Count == 0), result.Detail);
        }

        foreach (var test in root.GetProperty("client_version_cases").EnumerateArray())
        {
            var platform = test.GetProperty("platform").GetString();
            string id = test.GetProperty("id").GetString()!;
            string client = test.GetProperty("client_version").GetString()!;
            string minimum = test.GetProperty("minimum").GetString()!;
            bool accepted = test.GetProperty("accept").GetBoolean();
            if (platform == "windows")
            {
                var status = accepted ? CatalogError.None : CatalogError.Incompatible;
                var result = DictionaryCatalog.Load(path, Version.Parse(client));
                using var index = JsonDocument.Parse(File.ReadAllBytes(path));
                var pinnedMinimum = index.RootElement.GetProperty("min_client_versions").GetProperty("windows");
                Check("Windows load-time version gate", id, pinnedMinimum.GetString() == minimum &&
                    result.Error == status && (accepted || result.Entries.Count == 0), result.Detail);
            }
            else
            {
                // The Android version vectors are shared reference cases. Windows only gates its own client version.
                bool compare = Version.Parse(client.Replace("-fusion.", ".", StringComparison.Ordinal)) >= Version.Parse(minimum);
                Check("Android reference version vectors", id, platform == "android" && compare == accepted, null);
            }
        }

        Harness.CheckEqual(72, counts.Values.Sum(count => count.Total), "all shared cases exercised");
        foreach (var (outcome, (passed, total)) in counts)
            Console.WriteLine($"   {outcome}: {passed}/{total}");
    }
}
