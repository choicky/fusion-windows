using System;
using System.IO;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;

namespace Fusion.Settings.Workspace;

internal sealed record UpdateResult(string Message, Uri? Release = null);

internal sealed class UpdateCheck(HttpClient client)
{
    private const string Repository = "choicky/fusion-windows";
    private const int PageSize = 100;
    // Allow substantial release notes but bound memory per page and total work per click.
    internal const int MaxBytes = 4 * 1024 * 1024;
    private const int MaxPages = 20;
    private int running;

    private static Version? Parse(string text) =>
        text.All(c => char.IsAsciiDigit(c) || c == '.') && Version.TryParse(text, out var value)
        && value.Build >= 0 && value.Revision == -1 && value.ToString() == text ? value : null;

    // Null means the page went away or another click already owns the result.
    internal async Task<UpdateResult?> RunAsync(string build, CancellationToken cancellationToken)
    {
        if (Interlocked.Exchange(ref running, 1) != 0)
            return null;
        try
        {
            var parts = build.Split('+');
            if (parts.Length > 2 || (parts.Length == 2 && (parts[1].Length == 0 ||
                !parts[1].All(c => char.IsAsciiLetterOrDigit(c) || c is '.' or '-'))) ||
                Parse(parts[0]) is not { } current)
                return new("无法读取当前版本，请检查安装文件。");

            using var timeout = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
            timeout.CancelAfter(TimeSpan.FromSeconds(20));
            Version? newest = null;
            for (int page = 1; page <= MaxPages; page++)
            {
                timeout.Token.ThrowIfCancellationRequested();
                using var request = new HttpRequestMessage(HttpMethod.Get, new Uri(FormattableString.Invariant(
                    $"https://api.github.com/repos/{Repository}/releases?per_page={PageSize}&page={page}")));
                request.Headers.UserAgent.ParseAdd("Fusion-Update-Check");
                using var response = await client.SendAsync(request, HttpCompletionOption.ResponseHeadersRead,
                    timeout.Token).ConfigureAwait(false);
                if (!response.IsSuccessStatusCode)
                    return new(response.StatusCode switch
                    {
                        HttpStatusCode.TooManyRequests => "请求过多，请稍后再试。",
                        HttpStatusCode.Forbidden => "GitHub 拒绝了请求，可能已达到访问次数限制，请稍后再试。",
                        HttpStatusCode.NotFound => "未找到 Fusion 的发布列表，请稍后再试。",
                        _ => $"无法获取发布列表（HTTP {(int)response.StatusCode}），请稍后再试。",
                    });

                using var json = await ReadAsync(response.Content, timeout.Token).ConfigureAwait(false);
                var releases = json.RootElement;
                if (releases.ValueKind != JsonValueKind.Array)
                    throw new JsonException();
                foreach (var release in releases.EnumerateArray())
                {
                    if (release.ValueKind != JsonValueKind.Object ||
                        !release.TryGetProperty("draft", out var draft) ||
                        draft.ValueKind is not (JsonValueKind.True or JsonValueKind.False))
                        throw new JsonException();
                    if (draft.GetBoolean())
                        continue;
                    if (!release.TryGetProperty("tag_name", out var tag) || tag.ValueKind != JsonValueKind.String)
                        throw new JsonException();
                    // Published pre-releases count. Never follow a URL supplied in the body.
                    if (tag.GetString() is { } name && name.StartsWith('v') &&
                        Parse(name[1..]) is { } version && version > newest)
                        newest = version;
                }

                timeout.Token.ThrowIfCancellationRequested();
                // Only use Link as a continuation signal, rebuilding the next URI ourselves.
                bool more = response.Headers.TryGetValues("Link", out var links)
                    ? links.Any(line => line.Contains("rel=\"next\"", StringComparison.OrdinalIgnoreCase))
                    : releases.GetArrayLength() == PageSize;
                if (more)
                    continue;
                if (newest == null)
                    return new("发布列表中没有可识别的 Windows 版本，请稍后再试。");
                return newest > current
                    ? new($"发现新版本 {newest}", new Uri($"https://github.com/{Repository}/releases/tag/v{newest}"))
                    : new("已是最新版本");
            }
            return new("发布列表过长，未能检查全部版本。");
        }
        catch (OperationCanceledException)
        {
            return cancellationToken.IsCancellationRequested ? null : new("检查更新超时，请稍后再试。");
        }
        catch (InvalidDataException) { return new("发布列表过大，无法检查更新。"); }
        catch (JsonException) { return new("无法识别 GitHub 返回的发布列表，请稍后再试。"); }
        catch (Exception error) when (error is HttpRequestException or IOException)
        {
            return cancellationToken.IsCancellationRequested ? null : new("无法连接 GitHub，请检查网络后重试。");
        }
        finally { Volatile.Write(ref running, 0); }
    }

    private static async Task<JsonDocument> ReadAsync(HttpContent content, CancellationToken token)
    {
        if (content.Headers.ContentLength > MaxBytes)
            throw new InvalidDataException();
        using var input = await content.ReadAsStreamAsync(token).ConfigureAwait(false);
        using var data = new MemoryStream();
        byte[] buffer = new byte[16384];
        int count;
        while ((count = await input.ReadAsync(buffer, token).ConfigureAwait(false)) > 0)
        {
            if (data.Length + count > MaxBytes)
                throw new InvalidDataException();
            data.Write(buffer, 0, count);
        }
        return JsonDocument.Parse(data.GetBuffer().AsMemory(0, (int)data.Length));
    }
}
