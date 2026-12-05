using System;
using System.IO;
using System.Net;
using System.Net.Http;
using System.Net.Http.Headers;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;

namespace Fusion.Settings.Dictionaries;

/// <summary>Reason an asset could not be downloaded and verified.</summary>
public enum DownloadError { None, Cancelled, Paused, NotEnoughSpace, Network, SizeMismatch, HashMismatch, Storage }

/// <summary>Verified artifact path on success. Dispose after Host import to remove the staging file.</summary>
public sealed class DictionaryDownloadResult : IDisposable
{
    internal DictionaryDownloadResult(DownloadError error, string? path = null)
    {
        Error = error;
        Path = path;
    }

    public DownloadError Error { get; }
    public string? Path { get; }

    public void Dispose()
    {
        if (Path != null)
        {
            File.Delete(Path);
            Directory.Delete(System.IO.Path.GetDirectoryName(Path)!);
        }
    }
}

/// <summary>Verified license and notice text on success. Both are absent on failure.</summary>
public sealed record DictionaryTermsResult(DownloadError Error, string? License, string? Notice);

/// <summary>Downloads assets for a validated catalog entry from a pinned HTTPS release.</summary>
public sealed class DictionaryDownloader
{
    private const int BufferSize = 64 * 1024;
    private const int MaximumTermsBytes = 1024 * 1024;
    private const int MaximumSidecarBytes = 4096;
    private readonly HttpClient client;
    private readonly Uri release;
    private readonly string releaseTag;
    private readonly string cacheRoot;

    /// <summary>Uses the caller's HTTP client, pinned repository and tag, and private writable cache.</summary>
    public DictionaryDownloader(HttpClient client, string repository, string tag, string cacheRoot)
    {
        this.client = client;
        this.cacheRoot = cacheRoot;
        releaseTag = tag;
        release = new Uri($"https://github.com/{repository}/releases/download/" + Uri.EscapeDataString(tag) + "/");
    }

    /// <summary>Returns the saved offset for an entry still matching this release, or zero.</summary>
    public long GetPausedBytes(DictionaryCatalogEntry entry)
    {
        try
        {
            return GetSavedLength(For(entry), Identity(entry));
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            return 0;
        }
    }

    /// <summary>Discards a paused transfer. An active transfer must be cancelled through its token.</summary>
    public DownloadError CancelPaused(DictionaryCatalogEntry entry)
    {
        try
        {
            if (!Directory.Exists(cacheRoot))
                return DownloadError.None;

            var paths = For(entry);
            using var lease = Acquire(paths);
            Discard(paths);
            return DownloadError.None;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            return DownloadError.Storage;
        }
    }

    /// <summary>
    /// Downloads or resumes against the supplied catalog entry. Progress is total bytes on disk.
    /// Pause keeps the partial and its identity across sessions; cancel takes precedence and removes both.
    /// Other failures discard the partial. Only a size- and SHA-256-verified file is returned.
    /// Concurrent operations on one artifact fail with Storage while the other transfer owns the cache.
    /// </summary>
    public async Task<DictionaryDownloadResult> DownloadAsync(DictionaryCatalogEntry entry,
        IProgress<long>? progress, CancellationToken cancellationToken, CancellationToken pauseToken = default)
    {
        var paths = For(entry);
        try
        {
            Directory.CreateDirectory(cacheRoot);
            using var lease = Acquire(paths);
            using var stop = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken, pauseToken);
            var identity = Identity(entry);
            var error = DownloadError.Storage;
            try
            {
                error = await ReceiveArtifactAsync(entry, paths, identity, progress, stop.Token).ConfigureAwait(false);
                stop.Token.ThrowIfCancellationRequested();
                if (error != DownloadError.None)
                    return new(error);

                error = DownloadError.Storage;
                string directory = Path.Combine(cacheRoot, "verified-" + Guid.NewGuid().ToString("N"));
                Directory.CreateDirectory(directory);
                string artifact = Path.Combine(directory, entry.Artifact);
                try
                {
                    File.Delete(paths.Sidecar);
                    File.Move(paths.Partial, artifact);
                }
                catch
                {
                    error = DownloadError.Storage;
                    Directory.Delete(directory);
                    throw;
                }
                error = DownloadError.None;
                return new(error, artifact);
            }
            catch (OperationCanceledException) when (stop.IsCancellationRequested)
            {
                error = !cancellationToken.IsCancellationRequested && GetSavedLength(paths, identity) > 0
                    ? DownloadError.Paused : DownloadError.Cancelled;
                return new(error);
            }
            finally
            {
                if (error is not (DownloadError.Paused or DownloadError.None))
                    Discard(paths);
            }
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            return new(DownloadError.Storage);
        }
    }

    /// <summary>Verifies the license and notice before decoding them for display. No files are created.</summary>
    public async Task<DictionaryTermsResult> FetchTermsAsync(DictionaryCatalogEntry entry,
        CancellationToken cancellationToken)
    {
        using var license = new MemoryStream();
        using var notice = new MemoryStream();
        var error = await TransferAsync(entry.LicenseFile, license, 0, null, MaximumTermsBytes,
            null, cancellationToken).ConfigureAwait(false);
        if (error == DownloadError.None)
            error = await VerifyAsync(license, entry.LicenseHash, cancellationToken).ConfigureAwait(false);
        if (error == DownloadError.None)
            error = await TransferAsync(entry.NoticeFile, notice, 0, null, MaximumTermsBytes,
                null, cancellationToken).ConfigureAwait(false);
        if (error == DownloadError.None)
            error = await VerifyAsync(notice, entry.NoticeHash, cancellationToken).ConfigureAwait(false);
        return error == DownloadError.None
            ? new(error, Encoding.UTF8.GetString(license.ToArray()), Encoding.UTF8.GetString(notice.ToArray()))
            : new(error, null, null);
    }

    private async Task<DownloadError> ReceiveArtifactAsync(DictionaryCatalogEntry entry, CachePaths paths,
        ResumeIdentity identity, IProgress<long>? progress, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        long offset = GetSavedLength(paths, identity);
        if (offset == 0)
            Discard(paths);

        var drive = new DriveInfo(Path.GetPathRoot(Path.GetFullPath(cacheRoot))!);
        if (drive.AvailableFreeSpace < entry.Size - offset)
            return DownloadError.NotEnoughSpace;

        if (offset == 0)
            File.WriteAllText(paths.Sidecar, JsonSerializer.Serialize(identity));

        await using var file = new FileStream(paths.Partial, FileMode.OpenOrCreate, FileAccess.ReadWrite,
            FileShare.Read, BufferSize, FileOptions.Asynchronous);
        file.Position = offset;
        progress?.Report(offset);
        if (offset < entry.Size)
        {
            var error = await TransferAsync(entry.Artifact, file, offset, entry.Size, entry.Size,
                progress, token).ConfigureAwait(false);
            if (error != DownloadError.None)
                return error;
        }
        return await VerifyAsync(file, entry.ArtifactHash, token).ConfigureAwait(false);
    }

    private async Task<DownloadError> TransferAsync(string name, Stream destination, long offset,
        long? exactSize, long limit, IProgress<long>? progress, CancellationToken token)
    {
        try
        {
            using var request = new HttpRequestMessage(HttpMethod.Get, new Uri(release, name));
            if (offset > 0)
                request.Headers.Range = new RangeHeaderValue(offset, null);
            using var response = await client.SendAsync(request, HttpCompletionOption.ResponseHeadersRead, token)
                .ConfigureAwait(false);
            if (offset > 0 && response.StatusCode == HttpStatusCode.OK)
            {
                destination.SetLength(0);
                destination.Position = 0;
                offset = 0;
                progress?.Report(0);
            }
            else if (offset > 0 && (response.StatusCode == HttpStatusCode.RequestedRangeNotSatisfiable ||
                (response.StatusCode == HttpStatusCode.PartialContent &&
                    !MatchesRange(response.Content.Headers.ContentRange, offset, limit))))
            {
                destination.SetLength(0);
                destination.Position = 0;
                progress?.Report(0);
                response.Dispose();
                return await TransferAsync(name, destination, 0, exactSize, limit, progress, token)
                    .ConfigureAwait(false);
            }
            response.EnsureSuccessStatusCode();
            if (response.StatusCode != (offset == 0 ? HttpStatusCode.OK : HttpStatusCode.PartialContent))
                return DownloadError.Network;

            if (response.Content.Headers.ContentLength is long length &&
                (length > limit - offset || (exactSize is long size && size - offset != length)))
                return DownloadError.SizeMismatch;

            await using var body = await response.Content.ReadAsStreamAsync(token).ConfigureAwait(false);
            var buffer = new byte[BufferSize];
            long received = offset;
            while (true)
            {
                int count;
                try
                {
                    count = await body.ReadAsync(buffer.AsMemory(), token).ConfigureAwait(false);
                }
                catch (IOException)
                {
                    return DownloadError.Network;
                }
                if (count == 0)
                    break;
                if (count > limit - received)
                    return DownloadError.SizeMismatch;
                await destination.WriteAsync(buffer.AsMemory(0, count), token).ConfigureAwait(false);
                received += count;
                progress?.Report(received);
            }
            return exactSize.HasValue && exactSize.Value != received ? DownloadError.SizeMismatch : DownloadError.None;
        }
        catch (OperationCanceledException)
        {
            return token.IsCancellationRequested ? DownloadError.Cancelled : DownloadError.Network;
        }
        catch (Exception ex) when (ex is HttpRequestException or HttpIOException)
        {
            return DownloadError.Network;
        }
    }

    private static bool MatchesRange(ContentRangeHeaderValue? range, long from, long length) =>
        range is not null && string.Equals(range.Unit, "bytes", StringComparison.OrdinalIgnoreCase)
            && range.From == from && range.To == length - 1 && range.Length == length;

    private static async Task<DownloadError> VerifyAsync(Stream data, string hash, CancellationToken token)
    {
        try
        {
            data.Position = 0;
            var digest = await SHA256.HashDataAsync(data, token).ConfigureAwait(false);
            return string.Equals(Convert.ToHexString(digest), hash, StringComparison.OrdinalIgnoreCase)
                ? DownloadError.None : DownloadError.HashMismatch;
        }
        catch (OperationCanceledException) when (token.IsCancellationRequested)
        {
            return DownloadError.Cancelled;
        }
    }

    private sealed record ResumeIdentity(string Id, long Size, string Sha256, string ReleaseTag);
    private sealed record CachePaths(string Partial, string Sidecar, string Lease);

    private ResumeIdentity Identity(DictionaryCatalogEntry entry) =>
        new(entry.Id, entry.Size, entry.ArtifactHash.ToLowerInvariant(), releaseTag);

    private CachePaths For(DictionaryCatalogEntry entry)
    {
        var stem = Path.Combine(cacheRoot, entry.Id);
        return new(stem + ".part", stem + ".json", stem + ".lock");
    }

    private static FileStream Acquire(CachePaths paths) => new(paths.Lease, FileMode.OpenOrCreate,
        FileAccess.ReadWrite, FileShare.None, 1, FileOptions.DeleteOnClose);

    private static long GetSavedLength(CachePaths paths, ResumeIdentity identity)
    {
        if (!File.Exists(paths.Partial) || !File.Exists(paths.Sidecar))
            return 0;

        try
        {
            using var stream = File.OpenRead(paths.Sidecar);
            if (stream.Length > MaximumSidecarBytes || JsonSerializer.Deserialize<ResumeIdentity>(stream) != identity)
                return 0;

            long length = new FileInfo(paths.Partial).Length;
            return length <= identity.Size ? length : 0;
        }
        catch (JsonException)
        {
            return 0;
        }
    }

    private static void Discard(CachePaths paths)
    {
        File.Delete(paths.Partial);
        File.Delete(paths.Sidecar);
    }
}
