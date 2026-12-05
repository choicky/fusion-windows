using System;
using System.Collections.Generic;
using System.IO;
using System.Security.Cryptography;
using System.Text;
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
        string sourceRevision, string attributionZh, string limitationsZh, string modificationStatementZh)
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
        AttributionZh = attributionZh;
        LimitationsZh = limitationsZh;
        ModificationStatementZh = modificationStatementZh;
    }

    public string Id { get; }
    public string DisplayName { get; }
    public string CanonicalName { get; }
    public string ChineseName { get; }
    public DictionaryCategory Category { get; }
    public Uri SourceRepository { get; }
    public string SourceRevision { get; }
    public string AttributionZh { get; }
    public string LimitationsZh { get; }
    public string ModificationStatementZh { get; }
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
public enum CatalogError { None, Unreadable, Invalid, InvalidSemantics, Incompatible, HashMismatch }

/// <summary>Returns an approved catalog or a failure with an empty catalog and diagnostic.</summary>
public sealed record CatalogResult(IReadOnlyList<DictionaryCatalogEntry> Entries, CatalogError Error, string? Detail,
    string? GeneralRecommendationZh = null, string? ProperNounRecommendationZh = null);

/// <summary>Loads the pinned index staged by the package.</summary>
public static partial class DictionaryCatalog
{
    public const string Schema = "fcitx5-moqi-dictionary-index-v4";

    /// <summary>Validates the v4 index and, when provided, the pin for the exact bytes being parsed.</summary>
    public static CatalogResult Load(string indexPath, Version productVersion, string? expectedSha256 = null)
    {
        try
        {
            using var stream = File.OpenRead(indexPath);
            if (expectedSha256 is not null)
            {
                if (!string.Equals(Convert.ToHexString(SHA256.HashData(stream)), expectedSha256, StringComparison.OrdinalIgnoreCase))
                    return Failure(CatalogError.HashMismatch, "The packaged dictionary index does not match its SHA-256.");
                stream.Position = 0;
            }
            using var index = JsonDocument.Parse(stream);
            var root = index.RootElement;
            Require(Field(root, "schema") == Schema, "Unsupported catalog schema.");
            var semantics = new SemanticChecks();
            var minimum = root.GetProperty("min_client_versions");
            var windows = MinimumVersion(minimum, "windows", WindowsVersion(), semantics);
            _ = MinimumVersion(minimum, "android", AndroidVersion(), semantics);
            var categories = root.GetProperty("categories");
            string general = ReadRecommendation(categories, "general", semantics);
            string properNoun = ReadRecommendation(categories, "proper_noun", semantics);
            var build = root.GetProperty("build");
            Field(build, "converter");
            Field(build, "rule_version");
            foreach (string name in new[] { "fcitx5_commit", "kenlm_commit", "libime_commit" })
                ReadRevision(build, name);
            Hash(build, "pinyindict_sha256");
            if (build.TryGetProperty("librime_commit", out _) || build.TryGetProperty("rime_deployer_sha256", out _))
            {
                ReadRevision(build, "librime_commit");
                Hash(build, "rime_deployer_sha256");
            }
            var official = build.GetProperty("official");
            Https(official, "url", semantics);
            foreach (string name in new[] { "file", "revision", "normalization" })
                Field(official, name);
            Hash(official, "sha256");
            Hash(official, "sha256_unpacked");

            var entries = new List<DictionaryCatalogEntry>();
            var ids = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var item in root.GetProperty("dictionaries").EnumerateArray())
            {
                string id = Field(item, "id");
                Require(SafeId().IsMatch(id), $"Invalid dictionary id: {id}.");
                semantics.Check(ids.Add(id), $"Duplicate dictionary id: {id}.");
                string artifact = Field(item, "artifact");
                semantics.Check(artifact == id + ".dict", $"Invalid artifact name for {id}.");
                string licenseFile = Field(item, "license_file");
                string noticeFile = Field(item, "notice_file");
                semantics.Check(licenseFile == id + ".LICENSE" && noticeFile == id + ".NOTICE",
                    $"Invalid license or notice name for {id}.");
                string artifactHash = Hash(item, "sha256");
                string licenseHash = Hash(item, "license_sha256");
                string noticeHash = Hash(item, "notice_sha256");

                Field(item, "version");
                Field(item, "modification_statement");
                Field(item, "attribution");
                Field(item, "limitations");
                var attribution = Copy(item, "attribution_zh", 400, semantics);
                var limitations = Copy(item, "limitations_zh", 300, semantics);
                var modificationStatement = Copy(item, "modification_statement_zh", 300, semantics);
                string revision = ReadRevision(item, "source_revision");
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
                long size = PositiveInteger(item, "size", semantics);
                long count = PositiveInteger(item, "entry_count", semantics);
                var entry = new DictionaryCatalogEntry(id, Field(item, "display_name"), size, count,
                    Field(item, "license"), Https(item, "license_url", semantics)!, artifact, artifactHash,
                    licenseFile, licenseHash, noticeFile, noticeHash,
                    Field(item, "canonical_name"), Field(item, "display_name_zh"), category,
                    Https(item, "source_repository", semantics)!, revision, attribution, limitations,
                    modificationStatement);
                bool technical = item.GetProperty("technical_approved").GetBoolean();
                bool distribution = item.GetProperty("distribution_approved").GetBoolean();
                if (technical && distribution)
                    entries.Add(entry);
            }

            if (semantics.Error is { } error)
                return Failure(CatalogError.InvalidSemantics, error);
            if (productVersion < windows)
                return Failure(CatalogError.Incompatible, "This catalog requires Windows client " + windows + ".");
            return new(entries.AsReadOnly(), CatalogError.None, null, general, properNoun);
        }
        catch (Exception ex) when (ex is JsonException or KeyNotFoundException or InvalidOperationException
            or FormatException or InvalidDataException)
        {
            return Failure(CatalogError.Invalid, ex.Message);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            return Failure(CatalogError.Unreadable, ex.Message);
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

    private static Uri? Https(JsonElement item, string name, SemanticChecks semantics)
    {
        string value = Field(item, name);
        Require(HttpsShape().IsMatch(value), $"Invalid HTTPS URL: {name}.");
        bool valid = Uri.TryCreate(value, UriKind.Absolute, out var url) &&
            url.IsWellFormedOriginalString() && url.Host.Length > 0;
        semantics.Check(valid, $"Invalid HTTPS URL: {name}.");
        return url;
    }

    private static string ReadRevision(JsonElement item, string name)
    {
        string value = Field(item, name);
        Require(Revision().IsMatch(value), $"Invalid revision: {name}.");
        return value;
    }

    private static long PositiveInteger(JsonElement item, string name, SemanticChecks semantics)
    {
        var number = item.GetProperty(name);
        Require(number.TryGetDecimal(out var value) && value >= 1 && value <= long.MaxValue &&
            decimal.Truncate(value) == value, $"Invalid positive integer: {name}.");
        semantics.Check(number.TryGetInt64(out long integer), $"Expected an integer token: {name}.");
        return integer;
    }

    private static Version? MinimumVersion(JsonElement item, string name, Regex pattern, SemanticChecks semantics)
    {
        string value = Field(item, name);
        Require(pattern.IsMatch(value), $"Invalid minimum version: {name}.");
        semantics.Check(Version.TryParse(value, out var version), $"Invalid minimum version: {name}.");
        return version;
    }

    private static string ReadRecommendation(JsonElement categories, string name, SemanticChecks semantics)
    {
        var category = categories.GetProperty(name);
        Copy(category, "recommendation_en", 500, semantics);
        Copy(category, "recommendation_zh", 300, semantics);
        return Copy(category, "short_recommendation_zh", 80, semantics);
    }

    private static string Copy(JsonElement item, string name, int maximum, SemanticChecks semantics)
    {
        string value = item.GetProperty(name).GetString() ?? throw new InvalidDataException($"Missing text: {name}.");
        foreach (char character in value)
            Require(!char.IsControl(character) && character is not ('\u2028' or '\u2029'),
                $"Control or line separator in {name}.");

        int length = 0;
        foreach (var rune in value.Trim().EnumerateRunes())
            length++;
        semantics.Check(length > 0 && length <= maximum, $"Invalid text length: {name}.");
        return value;
    }

    private static CatalogResult Failure(CatalogError error, string detail) =>
        new(Array.Empty<DictionaryCatalogEntry>(), error, detail);

    // Check the entire structure before reporting the first semantic failure.
    private sealed class SemanticChecks
    {
        public string? Error { get; private set; }

        public void Check(bool condition, string message)
        {
            if (!condition)
                Error ??= message;
        }
    }

    private static void Require(bool condition, string message)
    {
        if (!condition)
            throw new InvalidDataException(message);
    }

    [GeneratedRegex(@"\A[0-9a-f]{64}\z")]
    private static partial Regex Sha256();

    [GeneratedRegex(@"\A[0-9]+[.][0-9]+[.][0-9]+\z")]
    private static partial Regex WindowsVersion();

    [GeneratedRegex(@"\A[0-9]+(?:[.][0-9]+){2,3}\z")]
    private static partial Regex AndroidVersion();

    [GeneratedRegex(@"\Ahttps://[^/?#\s]+(?:[/?#][^\s]*)?\z")]
    private static partial Regex HttpsShape();

    [GeneratedRegex(@"\A[0-9a-f]{40}\z")]
    private static partial Regex Revision();

    [GeneratedRegex(@"\A[a-z0-9]+(?:-[a-z0-9]+)*\z")]
    private static partial Regex SafeId();
}
