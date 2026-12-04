using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace Fusion.Settings.Dictionaries;

/// <summary>Metadata validated against the packaged dictionary release.</summary>
public sealed class DictionaryCatalogEntry
{
    internal DictionaryCatalogEntry(string id, string displayName, long size, long entryCount,
        string license, Uri licenseUrl, string artifact, string artifactHash,
        string licenseFile, string licenseHash, string noticeFile, string noticeHash)
    {
        Id = id;
        DisplayName = displayName;
        Size = size;
        EntryCount = entryCount;
        License = license;
        LicenseUrl = licenseUrl;
        Artifact = artifact;
        ArtifactHash = artifactHash;
        LicenseFile = licenseFile;
        LicenseHash = licenseHash;
        NoticeFile = noticeFile;
        NoticeHash = noticeHash;
    }

    public string Id { get; }
    public string DisplayName { get; }
    public long Size { get; }
    public long EntryCount { get; }
    public string License { get; }
    public Uri LicenseUrl { get; }
    internal string Artifact { get; }
    internal string ArtifactHash { get; }
    internal string LicenseFile { get; }
    internal string LicenseHash { get; }
    internal string NoticeFile { get; }
    internal string NoticeHash { get; }
}

/// <summary>Classifies a catalog load failure.</summary>
public enum CatalogError { None, Unreadable, Invalid }

/// <summary>Returns an approved catalog or a failure with an empty catalog and diagnostic.</summary>
public sealed record CatalogResult(IReadOnlyList<DictionaryCatalogEntry> Entries, CatalogError Error, string? Detail);

/// <summary>Loads the index and checksum assets staged by the package.</summary>
public static partial class DictionaryCatalog
{
    public const string Schema = "fcitx5-moqi-dictionary-index-v2";

    /// <summary>Validates both local files. Any error rejects the entire pair.</summary>
    public static CatalogResult Load(string indexPath, string checksumsPath)
    {
        try
        {
            using var stream = File.OpenRead(indexPath);
            using var index = JsonDocument.Parse(stream);
            var sums = new Dictionary<string, string>(StringComparer.Ordinal);
            foreach (string line in File.ReadLines(checksumsPath))
            {
                var match = ChecksumLine().Match(line);
                Require(match.Success && sums.TryAdd(match.Groups[2].Value, match.Groups[1].Value),
                    "Invalid or duplicate SHA256SUMS line.");
            }

            var root = index.RootElement;
            Require(Field(root, "schema") == Schema, "Unsupported catalog schema.");
            var build = root.GetProperty("build");
            foreach (string name in new[] { "converter", "rule_version", "fcitx5_commit", "kenlm_commit", "libime_commit" })
                Field(build, name);
            Hash(build, "pinyindict_sha256");
            var official = build.GetProperty("official");
            foreach (string name in new[] { "url", "file", "revision", "normalization" })
                Field(official, name);
            Hash(official, "sha256");
            Hash(official, "sha256_unpacked");

            var entries = new List<DictionaryCatalogEntry>();
            var ids = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var item in root.GetProperty("dictionaries").EnumerateArray())
            {
                string id = Field(item, "id");
                Require(SafeId().IsMatch(id) && ids.Add(id), $"Invalid or duplicate dictionary id: {id}.");
                string artifact = Field(item, "artifact");
                Require(artifact == id + ".dict", $"Invalid artifact name for {id}.");
                string licenseFile = Field(item, "license_file");
                string noticeFile = Field(item, "notice_file");
                Require(licenseFile == id + ".LICENSE" && noticeFile == id + ".NOTICE",
                    $"Invalid license or notice name for {id}.");
                string artifactHash = Hash(item, "sha256");
                string licenseHash = Hash(item, "license_sha256");
                Require(string.Equals(Sum(sums, artifact), artifactHash, StringComparison.OrdinalIgnoreCase),
                    $"Index and SHA256SUMS disagree for {artifact}.");
                Require(string.Equals(Sum(sums, licenseFile), licenseHash, StringComparison.OrdinalIgnoreCase),
                    $"Index and SHA256SUMS disagree for {licenseFile}.");
                string noticeHash = Sum(sums, noticeFile);

                foreach (string name in new[] { "version", "source_repository", "source_revision",
                    "attribution", "modification_statement" })
                    Field(item, name);
                Hash(item, "source_input_sha256");
                var compatibility = item.GetProperty("compatibility");
                Require(Field(compatibility, "format") == "LibIME pinyindict", $"Unsupported format for {id}.");
                Field(compatibility, "official_dictionary");
                Field(compatibility, "converter_rule");
                long size = item.GetProperty("size").GetInt64();
                long count = item.GetProperty("entry_count").GetInt64();
                Require(size > 0 && count > 0, $"Invalid size or entry count for {id}.");
                Require(Uri.TryCreate(Field(item, "license_url"), UriKind.Absolute, out var licenseUrl)
                    && licenseUrl.Scheme == Uri.UriSchemeHttps, $"Invalid license URL for {id}.");
                var entry = new DictionaryCatalogEntry(id, Field(item, "display_name"), size, count,
                    Field(item, "license"), licenseUrl!, artifact, artifactHash,
                    licenseFile, licenseHash, noticeFile, noticeHash);
                bool technical = item.GetProperty("technical_approved").GetBoolean();
                bool distribution = item.GetProperty("distribution_approved").GetBoolean();
                if (technical && distribution)
                    entries.Add(entry);
            }

            return new(entries.AsReadOnly(), CatalogError.None, null);
        }
        catch (Exception ex) when (ex is JsonException or KeyNotFoundException or InvalidOperationException
            or FormatException or InvalidDataException)
        {
            return new(Array.Empty<DictionaryCatalogEntry>(), CatalogError.Invalid, ex.Message);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            return new(Array.Empty<DictionaryCatalogEntry>(), CatalogError.Unreadable, ex.Message);
        }
    }

    private static string Field(JsonElement item, string name)
    {
        string? value = item.GetProperty(name).GetString();
        return !string.IsNullOrWhiteSpace(value) ? value : throw new InvalidDataException($"Empty field: {name}.");
    }

    private static string Hash(JsonElement item, string name)
    {
        string value = Field(item, name);
        Require(Sha256().IsMatch(value), $"Invalid SHA-256: {name}.");
        return value;
    }

    private static string Sum(Dictionary<string, string> sums, string name) =>
        sums.TryGetValue(name, out string? value) ? value : throw new InvalidDataException($"Missing checksum for {name}.");

    private static void Require(bool condition, string message)
    {
        if (!condition)
            throw new InvalidDataException(message);
    }

    [GeneratedRegex(@"\A[0-9a-fA-F]{64}\z")]
    private static partial Regex Sha256();

    [GeneratedRegex(@"\A([0-9a-fA-F]{64})  ([a-z0-9][a-z0-9.-]*[.](?:dict|LICENSE|NOTICE))\z")]
    private static partial Regex ChecksumLine();

    [GeneratedRegex(@"\A[a-z0-9]+(?:-[a-z0-9]+)*\z")]
    private static partial Regex SafeId();
}
