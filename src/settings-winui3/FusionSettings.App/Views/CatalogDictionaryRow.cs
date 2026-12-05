using System;
using System.Globalization;
using System.Threading;
using System.Threading.Tasks;
using Fusion.Settings.App.Services;
using Fusion.Settings.Dictionaries;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

internal sealed class CatalogDictionaryRow : ContentControl
{
    private readonly DictionaryPageSession session;
    private readonly DictionaryCatalogEntry entry;
    private readonly string label;
    private readonly TextBlock status = PageChrome.Note(string.Empty);
    private readonly StackPanel actions = new() { Orientation = Orientation.Horizontal, Spacing = 8 };
    private readonly ProgressBar progress;
    private readonly TextBlock notice = PageChrome.Note(string.Empty);
    private CancellationTokenSource? cancel;
    private CancellationTokenSource? pause;
    private DictionaryTermsResult? terms;

    public CatalogDictionaryRow(DictionaryPageSession session, DictionaryCatalogEntry entry)
    {
        this.session = session;
        this.entry = entry;
        label = $"{entry.ChineseName} / {entry.CanonicalName}";
        progress = DictionaryControls.Name(new ProgressBar { Maximum = entry.Size }, label + " 下载进度");
        var details = new StackPanel { Spacing = 6 };
        details.Children.Add(DictionaryControls.Name(new HyperlinkButton
            { Content = entry.License, NavigateUri = entry.LicenseUrl }, label + " 许可证 " + entry.License));
        details.Children.Add(DictionaryControls.Name(new HyperlinkButton
            { Content = entry.SourceRepository.AbsoluteUri, NavigateUri = entry.SourceRepository }, label + " 来源仓库"));
        details.Children.Add(PageChrome.Note(entry.SourceRevision));
        details.Children.Add(PageChrome.Note(entry.Attribution));
        details.Children.Add(PageChrome.Note(entry.Limitations));
        details.Children.Add(notice);
        var disclosure = DictionaryControls.Name(new Expander
        {
            Header = "许可证与来源",
            Content = details,
            HorizontalAlignment = HorizontalAlignment.Stretch,
        }, label + " 许可证与来源");
        disclosure.Expanding += async (_, _) =>
        {
            notice.Text = "正在验证声明…";
            var verified = await ReadTermsAsync();
            notice.Text = verified.Notice ?? "无法验证声明。";
        };

        var content = new StackPanel { Spacing = 6 };
        content.Children.Add(new TextBlock
        {
            Text = label,
            TextWrapping = TextWrapping.Wrap,
            Style = (Style)Application.Current.Resources["BodyStrongTextBlockStyle"],
        });
        content.Children.Add(status);
        content.Children.Add(actions);
        content.Children.Add(progress);
        content.Children.Add(disclosure);
        Content = content;
        Unloaded += (_, _) => pause?.Cancel();
    }

    public void RenderState()
    {
        var installed = session.FindInstalled(entry);
        var saved = session.Downloader?.GetPausedBytes(entry) ?? 0;
        var transfer = pause != null ? DictionaryTransfer.Active :
            saved > 0 ? DictionaryTransfer.Paused : DictionaryTransfer.Idle;
        var state = DictionaryRowState.Resolve(entry, installed, session.InstalledHash(entry),
            transfer, session.Installed != null && !session.Busy);
        var description = state.State switch
        {
            DictionaryState.Downloading => "下载中",
            DictionaryState.Paused => "已暂停",
            DictionaryState.InstalledDisabled => "已安装·已停用",
            DictionaryState.Enabled => "已启用",
            DictionaryState.UpdateAvailable => "有更新",
            _ => "未安装",
        };
        status.Text = string.Create(CultureInfo.CurrentCulture,
            $"{entry.Size / 1_000_000.0:N1} MB · {entry.EntryCount:N0} 条 · {description}");
        actions.Children.Clear();
        void Add(DictionaryActions action, string text, Func<Task> run, bool available = true)
        {
            if (state.Allows(action))
                actions.Children.Add(DictionaryControls.Button(text, label + " " + text, run, available));
        }

        Add(DictionaryActions.Download, "下载", () => DownloadAsync(update: false), session.Downloader != null);
        Add(DictionaryActions.Pause, "暂停", () => { pause?.Cancel(); return Task.CompletedTask; });
        Add(DictionaryActions.Resume, "继续", () => DownloadAsync(update: installed != null));
        Add(DictionaryActions.Cancel, "取消", CancelAsync, !session.Busy || cancel != null);
        if (installed is not null && state.Allows(DictionaryActions.Toggle))
            actions.Children.Add(DictionaryControls.Toggle(session, installed, label));
        if (installed is not null && state.Allows(DictionaryActions.Delete))
            Add(DictionaryActions.Delete, "删除", () => DictionaryControls.DeleteAsync(session, XamlRoot, installed, label));
        Add(DictionaryActions.Update, "更新", () => DownloadAsync(update: true), session.Downloader != null);
        progress.Visibility = transfer == DictionaryTransfer.Idle ? Visibility.Collapsed : Visibility.Visible;
        if (pause == null)
            progress.Value = saved;
    }

    private Task CancelAsync()
    {
        if (cancel != null)
        {
            cancel.Cancel();
            return Task.CompletedTask;
        }

        return session.RunAsync(() =>
        {
            var result = session.Downloader?.CancelPaused(entry) ?? DownloadError.Storage;
            ReportDownload(result == DownloadError.None ? DownloadError.Cancelled : result);
            return Task.CompletedTask;
        });
    }

    private async Task<DictionaryTermsResult> ReadTermsAsync()
    {
        if (terms is { Error: DownloadError.None })
            return terms;
        var result = session.Downloader is { } downloader
            ? await downloader.FetchTermsAsync(entry, default)
            : new DictionaryTermsResult(DownloadError.Storage, null, null);
        if (result.Error == DownloadError.None)
            terms = result;
        return result;
    }

    private Task DownloadAsync(bool update) => session.RunAsync(async () =>
    {
        if (session.Downloader is not { } downloader)
            return;
        if (!session.LicenseAccepted(entry))
        {
            var verified = await ReadTermsAsync();
            if (verified.Error != DownloadError.None)
            {
                ReportDownload(verified.Error);
                return;
            }
            var disclosure = new StackPanel { Spacing = 8 };
            disclosure.Children.Add(PageChrome.Note(entry.License));
            disclosure.Children.Add(PageChrome.Note(verified.License ?? string.Empty));
            disclosure.Children.Add(PageChrome.Note(verified.Notice ?? string.Empty));
            var scroll = new ScrollViewer { Content = disclosure, MaxHeight = 360 };
            if (!await DictionaryControls.ConfirmAsync(XamlRoot, label, "接受并下载", "取消", scroll))
                return;
            session.AcceptLicense(entry);
        }
        if (XamlRoot == null)
            return;

        using var cancelSource = new CancellationTokenSource();
        using var pauseSource = new CancellationTokenSource();
        cancel = cancelSource;
        pause = pauseSource;
        RenderState();
        try
        {
            using var result = await downloader.DownloadAsync(entry,
                new Progress<long>(bytes => progress.Value = bytes), cancelSource.Token, pauseSource.Token);
            if (result.Path is { } path && !cancelSource.IsCancellationRequested)
            {
                cancel = null;
                pause = null;
                RenderState();
                session.ApplyImport(await session.Client.ImportDictionaryAsync(path, overwrite: update,
                    enabledAfterImport: false, default), entry);
            }
            else
            {
                ReportDownload(result.Error == DownloadError.None ? DownloadError.Cancelled : result.Error);
            }
        }
        finally
        {
            cancel = null;
            pause = null;
        }
    });

    private void ReportDownload(DownloadError error)
    {
        var description = error switch
        {
            DownloadError.Paused => "下载已暂停。",
            DownloadError.Cancelled => "下载已取消。",
            DownloadError.NotEnoughSpace => "磁盘空间不足。",
            DownloadError.Network => "下载时无法连接服务器。",
            DownloadError.SizeMismatch or DownloadError.HashMismatch => "下载文件未通过校验。",
            _ => "无法访问下载缓存。",
        };
        session.Report(label + "：" + description, error is DownloadError.Paused or DownloadError.Cancelled
            ? InfoBarSeverity.Informational : InfoBarSeverity.Error);
    }
}
