using System;
using System.Globalization;
using System.Net.Http;
using System.Reflection;
using System.Threading;
using Fusion.Settings.App.Controls;
using Fusion.Settings.Presentation;
using Fusion.Settings.Workspace;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

public sealed class AboutPage : SettingsPageBase
{
    private static readonly HttpClient Releases = new(new HttpClientHandler
    {
        AllowAutoRedirect = false,
        UseCookies = false,
    });

    private static SettingsRow VersionRow(string assemblyVersion)
    {
        string build = BuildVersion.Read(AppContext.BaseDirectory, string.Empty);
        var button = new Button { Content = "检查更新" };
        var row = new SettingsRow
        {
            Header = "版本",
            Description = build.Length == 0 ? assemblyVersion : build,
            Actions = button,
        };
        var check = new UpdateCheck(Releases);
        CancellationTokenSource? active = null;
        row.Unloaded += (_, _) => active?.Cancel();
        button.Click += async (_, _) =>
        {
            if (active != null)
                return;
            using var lifetime = new CancellationTokenSource();
            active = lifetime;
            button.IsEnabled = false;
            row.Details = null;
            row.Secondary = "正在检查更新…";
            try
            {
                var result = await check.RunAsync(build, lifetime.Token);
                if (lifetime.IsCancellationRequested || result == null)
                    return;
                row.Secondary = result.Message;
                if (result.Release != null)
                    row.Details = new HyperlinkButton { Content = "查看发布页面", NavigateUri = result.Release };
            }
            finally
            {
                active = null;
                if (!lifetime.IsCancellationRequested)
                    button.IsEnabled = true;
            }
        };
        return row;
    }

    protected override UIElement BuildContent()
    {
        var page = PageChrome.Create("关于", "版本与诊断", out var body);
        var assemblyVersion = typeof(AboutPage).Assembly.GetCustomAttribute<AssemblyInformationalVersionAttribute>()
            ?.InformationalVersion ?? "未知";
        PageChrome.AddSection(body, "版本", null,
        [
            VersionRow(assemblyVersion),
            new SettingsRow { Header = "输入法后台", Description = Workspace.IsConnected ? "已连接" : "未连接" },
        ]);

        var log = Workspace.Diagnostics;
        var diagnostics = new TextBox
        {
            Text = log.Count == 0 ? "本次运行还没有诊断记录。" : string.Join(Environment.NewLine, log),
            AcceptsReturn = true,
            IsReadOnly = true,
            TextWrapping = TextWrapping.Wrap,
            Height = 160,
        };
        var technical = new StackPanel { Spacing = 8 };
        technical.Children.Add(new SettingsRow { Header = "端点", Description = Workspace.Endpoint });
        technical.Children.Add(new SettingsRow
        {
            Header = "Host incarnation",
            Description = Workspace.IsConnected ? Workspace.HostIncarnation.ToString(CultureInfo.InvariantCulture) : "—",
        });
        technical.Children.Add(new SettingsRow { Header = "本次运行的诊断记录", Details = diagnostics });
        body.Children.Add(Expandable("诊断与技术信息", technical));

        var unsupported = new StackPanel { Spacing = 8 };
        foreach (var item in PresentationMap.Unsupported)
            unsupported.Children.Add(new SettingsRow
            {
                Header = item.Name,
                Description = item.Reason,
                Actions = item.Guide is null ? null : new HyperlinkButton
                {
                    Content = "使用指南",
                    NavigateUri = new Uri(item.Guide),
                },
            });
        body.Children.Add(Expandable("本版本暂不支持的设置", unsupported));
        return page;
    }
}
