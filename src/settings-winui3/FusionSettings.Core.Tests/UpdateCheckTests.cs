using System;
using System.IO;
using System.Net;
using System.Net.Http;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Fusion.Settings.Workspace;
using static Fusion.Settings.Tests.Harness;

namespace Fusion.Settings.Tests;

internal static class UpdateCheckTests
{
    private const string Sample = """[{"tag_name":"v0.10.0","draft":false,"prerelease":true,"html_url":"http://invalid.example/"}]""";
    private sealed class Fake(Func<int, CancellationToken, Task<HttpResponseMessage>> reply) : HttpMessageHandler
    {
        internal int Calls;

        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            Calls++;
            Check(request.Method == HttpMethod.Get && request.Content == null &&
                request.RequestUri?.AbsoluteUri ==
                    $"https://api.github.com/repos/choicky/fusion-windows/releases?per_page=100&page={Calls}" &&
                request.Headers.UserAgent.ToString() == "Fusion-Update-Check" &&
                !request.Headers.Contains("Cookie") && request.Headers.Authorization == null,
                "fixed HTTPS destination and anonymous request");
            return reply(Calls, token);
        }
    }

    private static HttpResponseMessage Response(string text, int status = 200) =>
        new((HttpStatusCode)status) { Content = new StringContent(text, Encoding.UTF8, "application/json") };

    private static async Task<UpdateResult> Read(string json, string build = "0.9.0", int status = 200)
    {
        using var client = new HttpClient(new Fake((_, _) => Task.FromResult(Response(json, status))));
        return (await new UpdateCheck(client).RunAsync(build, default))!;
    }

    internal static async Task RunAsync()
    {
        Section("Manual release list check with a fake HTTP handler");
        var root = Directory.CreateTempSubdirectory("update-version-");
        try
        {
            var app = root.CreateSubdirectory("bin/settings");
            var manifest = Path.Combine(root.FullName, "package.json");
            File.WriteAllText(manifest, "[]");
            Check(BuildVersion.Read(app.FullName, string.Empty).Length == 0, "non-object manifest");
            File.WriteAllText(manifest, """{"version":"0.10.0+abc"}""");
            Check((await Read(Sample, BuildVersion.Read(app.FullName, string.Empty))).Message ==
                "已是最新版本", "packaged build identity");
        }
        finally { root.Delete(true); }

        var result = await Read(Sample);
        Check(result.Message.Contains("0.10.0") && result.Release?.AbsoluteUri ==
            "https://github.com/choicky/fusion-windows/releases/tag/v0.10.0",
            "numeric comparison, published pre-release and locally built link");
        foreach (string build in new[] { "0.10.0", "0.10.0+abc", "1.0.0" })
            Check((await Read(Sample, build)).Message == "已是最新版本", "same version or older release");
        foreach (string build in new[] { "", "bad", "0.9", "0.9.0+", "0.9.0.1" })
            Check((await Read(Sample, build)).Message.Contains("当前版本"), "unknown build is a failure");
        var mixed = await Read("""
            [{"draft":true,"tag_name":"v9.0.0"},{"draft":false,"tag_name":"v2.0.0"},
            {"draft":false,"tag_name":"v1.0.0"},{"draft":false,"tag_name":"v3.0.0-beta"},
            {"draft":false,"tag_name":"owner-test-5.0.0"},{"draft":false,"tag_name":"v7.0.0+sha"}]
            """);
        Check(mixed.Message == "发现新版本 2.0.0", "reject drafts and foreign tags, do not trust order");
        foreach (string text in new[] { "[]", """[{"draft":false,"tag_name":"other"}]""" })
            Check((await Read(text)).Message.Contains("没有可识别"), "no applicable release");
        foreach (string text in new[] { "{", "{}", "[{}]", "[null]", """[{"draft":false,"tag_name":123}]""" })
            Check((await Read(text)).Message.Contains("无法识别"), "invalid response");
        Check((await Read(new string('x', UpdateCheck.MaxBytes + 1))).Message.Contains("过大"), "size bound");
        foreach (int status in new[] { 403, 404, 429, 500, 302 })
        {
            var error = await Read("", status: status);
            Check(error.Release == null && error.Message != "已是最新版本" && error.Message.Contains("稍后"),
                "HTTP error " + status);
        }

        using var pages = new Fake((page, _) =>
        {
            var response = Response(page == 1 ? """[{"draft":false,"tag_name":"v0.1.0"}]""" : Sample);
            if (page == 1)
                response.Headers.TryAddWithoutValidation("Link", "<http://invalid.example>; rel=\"next\"");
            return Task.FromResult(response);
        });
        using var paged = new HttpClient(pages);
        Check((await new UpdateCheck(paged).RunAsync("0.9.0", default))?.Release == result.Release &&
            pages.Calls == 2, "later page wins and untrusted next URL is ignored");

        using var offline = new HttpClient(new Fake((_, _) => throw new HttpRequestException()));
        Check((await new UpdateCheck(offline).RunAsync("0.5.0", default))!.Message.Contains("网络"), "offline");
        using var slow = new HttpClient(new Fake((_, _) => throw new TaskCanceledException()));
        Check((await new UpdateCheck(slow).RunAsync("0.5.0", default))!.Message.Contains("超时"), "timeout");

        using var handler = new Fake(async (_, token) =>
        {
            await Task.Delay(Timeout.Infinite, token);
            return Response(Sample);
        });
        using var client = new HttpClient(handler);
        using var closing = new CancellationTokenSource();
        var check = new UpdateCheck(client);
        var pending = check.RunAsync("0.5.0", closing.Token);
        Check(await check.RunAsync("0.5.0", closing.Token) == null && handler.Calls == 1, "double click ignored");
        closing.Cancel();
        Check(await pending == null, "closing the page cancels without a result");
    }
}
