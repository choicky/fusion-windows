using System;
using System.Globalization;
using System.Linq;
using System.Reflection;
using Fusion.Settings.App.Controls;
using Fusion.Settings.Presentation;
using Fusion.Settings.Workspace;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

public sealed class AboutPage : SettingsPageBase
{
    protected override UIElement BuildContent()
    {
        var page = PageChrome.Create("关于", "版本、备份与诊断", out var body);
        var assemblyVersion = typeof(AboutPage).Assembly.GetCustomAttribute<AssemblyInformationalVersionAttribute>()
            ?.InformationalVersion ?? "未知";
        PageChrome.AddSection(body, "版本", null,
        [
            new SettingsRow { Header = "版本", Description = BuildVersion.Read(AppContext.BaseDirectory, assemblyVersion) },
            new SettingsRow { Header = "输入法后台", Description = Workspace.IsConnected ? "已连接" : "未连接" },
        ]);

        new BackupSection(Workspace, this).AddTo(body);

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

        PageChrome.AddSection(body, "本版本暂不支持的设置", null, PresentationMap.Unsupported
            .Select(item => new SettingsRow
            {
                Header = item.Name,
                Description = item.Reason,
                Actions = item.Guide is null ? null : new HyperlinkButton
                {
                    Content = "使用指南",
                    NavigateUri = new Uri(item.Guide),
                },
            }));
        return page;
    }
}
