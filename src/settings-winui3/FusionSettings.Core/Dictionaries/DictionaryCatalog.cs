using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace Fusion.Settings.Dictionaries;

public enum DictionaryCategory { General, ProperNoun }

/// <summary>Metadata validated against the packaged dictionary release.</summary>
public sealed class DictionaryCatalogEntry
{
    internal DictionaryCatalogEntry(string id, string displayName, long size, long entryCount,
        string license, Uri licenseUrl, string artifact, string artifactHash,
        string licenseFile, string licenseHash, string noticeFile, string noticeHash,
        string canonicalName, string chineseName, DictionaryCategory category, Uri sourceRepository,
        string sourceRevision, string attribution, string limitations, string modificationStatement)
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
        CanonicalName = canonicalName;
        ChineseName = chineseName;
        Category = category;
        SourceRepository = sourceRepository;
        SourceRevision = sourceRevision;
        Attribution = attribution;
        Limitations = limitations;
        ModificationStatement = modificationStatement;
    }

    public string Id { get; }
    public string DisplayName { get; }
    public string CanonicalName { get; }
    public string ChineseName { get; }
    public DictionaryCategory Category { get; }
    public Uri SourceRepository { get; }
    public string SourceRevision { get; }
    public string Attribution { get; }
    public string Limitations { get; }
    public string ModificationStatement { get; }
    public long Size { get; }
    public long EntryCount { get; }
    public string License { get; }
    public Uri LicenseUrl { get; }
    internal string Artifact { get; }
    public string ArtifactHash { get; }
    internal string LicenseFile { get; }
    public string LicenseHash { get; }
    internal string NoticeFile { get; }
    internal string NoticeHash { get; }
}

/// <summary>Classifies a catalog load failure.</summary>
public enum CatalogError { None, Unreadable, Invalid }

/// <summary>Returns an approved catalog or a failure with an empty catalog and diagnostic.</summary>
public sealed record CatalogResult(IReadOnlyList<DictionaryCatalogEntry> Entries, CatalogError Error, string? Detail);

/// <summary>Loads the pinned index staged by the package.</summary>
public static partial class DictionaryCatalog
{
    public const string Schema = "fcitx5-moqi-dictionary-index-v3";

    /// <summary>Validates the v3 index for the supplied Windows product version. Any error rejects the catalog.</summary>
    public static CatalogResult Load(string indexPath, Version productVersion)
    {
        try
        {
            using var stream = File.OpenRead(indexPath);
            using var index = JsonDocument.Parse(stream);
            var root = index.RootElement;
            Require(Field(root, "schema") == Schema, "Unsupported catalog schema.");
            string minimum = Field(root.GetProperty("min_client_versions"), "windows");
            Require(ProductVersion().IsMatch(minimum) && Version.TryParse(minimum, out _),
                "Invalid minimum Windows version.");
            Require(productVersion >= Version.Parse(minimum), "This catalog requires Windows client " + minimum + ".");
            var build = root.GetProperty("build");
            foreach (string name in new[] { "converter", "rule_version", "fcitx5_commit", "kenlm_commit", "libime_commit" })
                Field(build, name);
            Hash(build, "pinyindict_sha256");
            if (build.TryGetProperty("librime_commit", out _) || build.TryGetProperty("rime_deployer_sha256", out _))
            {
                Field(build, "librime_commit");
                Hash(build, "rime_deployer_sha256");
            }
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
                string noticeHash = Hash(item, "notice_sha256");

                Field(item, "version");
                var modificationStatement = Field(item, "modification_statement");
                string revision = Field(item, "source_revision");
                Require(Revision().IsMatch(revision), $"Invalid source revision for {id}.");
                var category = Field(item, "category") switch
                {
                    "general" => DictionaryCategory.General,
                    "proper_noun" => DictionaryCategory.ProperNoun,
                    _ => throw new InvalidDataException($"Unknown dictionary category for {id}."),
                };
                Hash(item, "source_input_sha256");
                var compatibility = item.GetProperty("compatibility");
                Require(Field(compatibility, "format") == "LibIME pinyindict", $"Unsupported format for {id}.");
                Field(compatibility, "official_dictionary");
                Field(compatibility, "converter_rule");
                long size = item.GetProperty("size").GetInt64();
                long count = item.GetProperty("entry_count").GetInt64();
                Require(size > 0 && count > 0, $"Invalid size or entry count for {id}.");
                var entry = new DictionaryCatalogEntry(id, Field(item, "display_name"), size, count,
                    Field(item, "license"), Https(item, "license_url"), artifact, artifactHash,
                    licenseFile, licenseHash, noticeFile, noticeHash,
                    Field(item, "canonical_name"), Field(item, "display_name_zh"), category,
                    Https(item, "source_repository"), revision, Field(item, "attribution"), Field(item, "limitations"),
                    modificationStatement);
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

    private static Uri Https(JsonElement item, string name) =>
        Uri.TryCreate(Field(item, name), UriKind.Absolute, out var url) && url.Scheme == Uri.UriSchemeHttps
            ? url : throw new InvalidDataException($"Invalid HTTPS URL: {name}.");

    private static void Require(bool condition, string message)
    {
        if (!condition)
            throw new InvalidDataException(message);
    }

    [GeneratedRegex(@"\A[0-9a-fA-F]{64}\z")]
    private static partial Regex Sha256();

    [GeneratedRegex(@"\A[0-9]+[.][0-9]+[.][0-9]+\z")]
    private static partial Regex ProductVersion();

    [GeneratedRegex(@"\A[0-9a-f]{40}\z")]
    private static partial Regex Revision();

    [GeneratedRegex(@"\A[a-z0-9]+(?:-[a-z0-9]+)*\z")]
    private static partial Regex SafeId();
}
