using System;
using System.IO;
using System.Net.Http;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Threading.Tasks;

namespace Fusion.Settings.Dictionaries;

/// <summary>Reason an asset could not be downloaded and verified.</summary>
public enum DownloadError { None, Cancelled, NotEnoughSpace, Network, SizeMismatch, HashMismatch, Storage }

/// <summary>Verified artifact path on success. Dispose after Host import to remove the temporary directory.</summary>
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
            Directory.Delete(System.IO.Path.GetDirectoryName(Path)!, recursive: true);
    }
}

/// <summary>Verified license and notice text on success. Both are absent on failure.</summary>
public sealed record DictionaryTermsResult(DownloadError Error, string? License, string? Notice);

/// <summary>Downloads assets for a validated catalog entry from the pinned HTTPS release.</summary>
public sealed class DictionaryDownloader
{
    private const int BufferSize = 64 * 1024;
    private const int MaximumTermsBytes = 1024 * 1024;
    private readonly HttpClient client;
    private readonly Uri release;
    private readonly string tempRoot;

    /// <summary>Uses the caller-owned HTTP client, a pinned repository and release tag and a writable temporary root.</summary>
    public DictionaryDownloader(HttpClient client, string repository, string tag, string tempRoot)
    {
        this.client = client;
        this.tempRoot = tempRoot;
        release = new Uri($"https://github.com/{repository}/releases/download/" +
            Uri.EscapeDataString(tag) + "/");
    }

    /// <summary>Streams and verifies an artifact. Reports downloaded bytes and removes temporary data on failure.</summary>
    public async Task<DictionaryDownloadResult> DownloadAsync(DictionaryCatalogEntry entry,
        IProgress<long>? progress, CancellationToken cancellationToken)
    {
        string? directory = null;
        bool verified = false;
        try
        {
            cancellationToken.ThrowIfCancellationRequested();
            var drive = new DriveInfo(System.IO.Path.GetPathRoot(System.IO.Path.GetFullPath(tempRoot))!);
            if (drive.AvailableFreeSpace < entry.Size)
                return new(DownloadError.NotEnoughSpace);

            directory = System.IO.Path.Combine(tempRoot, "fusion-dictionary-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(directory);
            string path = System.IO.Path.Combine(directory, entry.Artifact);
            DownloadError error;
            await using (var file = new FileStream(path, FileMode.CreateNew, FileAccess.Write,
                FileShare.None, BufferSize, FileOptions.Asynchronous))
            {
                error = await TransferAsync(entry.Artifact, entry.ArtifactHash, entry.Size, entry.Size,
                    file, progress, cancellationToken).ConfigureAwait(false);
            }
            cancellationToken.ThrowIfCancellationRequested();
            verified = error == DownloadError.None;
            return new(error, verified ? path : null);
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
        {
            return new(DownloadError.Cancelled);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            return new(DownloadError.Storage);
        }
        finally
        {
            if (!verified && directory != null && Directory.Exists(directory))
                Directory.Delete(directory, recursive: true);
        }
    }

    /// <summary>Verifies the license and notice before decoding them for display. No files are created.</summary>
    public async Task<DictionaryTermsResult> FetchTermsAsync(DictionaryCatalogEntry entry,
        CancellationToken cancellationToken)
    {
        using var license = new MemoryStream();
        using var notice = new MemoryStream();
        var error = await TransferAsync(entry.LicenseFile, entry.LicenseHash, null, MaximumTermsBytes,
            license, null, cancellationToken).ConfigureAwait(false);
        if (error == DownloadError.None)
            error = await TransferAsync(entry.NoticeFile, entry.NoticeHash, null, MaximumTermsBytes,
                notice, null, cancellationToken).ConfigureAwait(false);
        return error == DownloadError.None
            ? new(error, Encoding.UTF8.GetString(license.ToArray()), Encoding.UTF8.GetString(notice.ToArray()))
            : new(error, null, null);
    }

    private async Task<DownloadError> TransferAsync(string name, string hash, long? exactSize, long limit,
        Stream destination, IProgress<long>? progress, CancellationToken cancellationToken)
    {
        try
        {
            using var response = await client.GetAsync(new Uri(release, name), HttpCompletionOption.ResponseHeadersRead,
                cancellationToken).ConfigureAwait(false);
            response.EnsureSuccessStatusCode();
            if (response.Content.Headers.ContentLength is long length &&
                (length > limit || (exactSize.HasValue && exactSize.Value != length)))
                return DownloadError.SizeMismatch;

            await using var body = await response.Content.ReadAsStreamAsync(cancellationToken).ConfigureAwait(false);
            using var digest = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
            var buffer = new byte[BufferSize];
            long received = 0;
            int count;
            while (true)
            {
                try
                {
                    count = await body.ReadAsync(buffer.AsMemory(), cancellationToken).ConfigureAwait(false);
                }
                catch (IOException)
                {
                    return DownloadError.Network;
                }
                if (count == 0)
                    break;
                received += count;
                if (received > limit)
                    return DownloadError.SizeMismatch;
                digest.AppendData(buffer, 0, count);
                await destination.WriteAsync(buffer.AsMemory(0, count), cancellationToken).ConfigureAwait(false);
                progress?.Report(received);
            }
            if (exactSize.HasValue && exactSize.Value != received)
                return DownloadError.SizeMismatch;

            return string.Equals(Convert.ToHexString(digest.GetHashAndReset()), hash, StringComparison.OrdinalIgnoreCase)
                ? DownloadError.None : DownloadError.HashMismatch;
        }
        catch (OperationCanceledException)
        {
            return cancellationToken.IsCancellationRequested ? DownloadError.Cancelled : DownloadError.Network;
        }
        catch (Exception ex) when (ex is HttpRequestException or HttpIOException)
        {
            return DownloadError.Network;
        }
    }
}
