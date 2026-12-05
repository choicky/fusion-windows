using System;
using System.Globalization;
using System.Threading;
using System.Threading.Tasks;
using System.Collections.Generic;
using Fusion.Settings.App.Controls;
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
    private readonly SettingsRow row;
    private readonly TextBlock progressText = PageChrome.Note(string.Empty);
    private readonly StackPanel transferDetails = new() { Spacing = 4 };
    private readonly StackPanel actions = new() { Orientation = Orientation.Horizontal, Spacing = 8 };
    private readonly ProgressBar progress;
    private CancellationTokenSource? cancel;
    private CancellationTokenSource? pause;
    private DictionaryTermsResult? terms;

    public CatalogDictionaryRow(DictionaryPageSession session, DictionaryCatalogEntry entry)
    {
        this.session = session;
        this.entry = entry;
        label = $"{entry.ChineseName} / {entry.CanonicalName}";
        progress = DictionaryControls.Name(new ProgressBar { Maximum = entry.Size }, label + " 下载进度");
        transferDetails.Children.Add(progressText);
        transferDetails.Children.Add(progress);
        row = new SettingsRow { Header = label, Actions = actions };
        HorizontalContentAlignment = HorizontalAlignment.Stretch;
        Content = row;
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
            DictionaryState.NotInstalled => " · 未安装",
            DictionaryState.Paused => " · 已暂停",
            DictionaryState.UpdateAvailable => " · 有更新",
            _ => string.Empty,
        };
        row.Secondary = string.Create(CultureInfo.CurrentCulture,
            $"{entry.Size / 1_000_000.0:N1} MB · {entry.EntryCount:N0} 条{description}");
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
        var menu = new List<MenuFlyoutItem>
        {
            DictionaryControls.MenuItem("许可证与来源…", ShowLicenseAsync, session.Downloader != null && !session.Busy),
        };
        if (state.Allows(DictionaryActions.Update))
            menu.Add(DictionaryControls.MenuItem("更新", () => DownloadAsync(update: true), session.Downloader != null));
        if (state.Allows(DictionaryActions.CheckUpdate))
            menu.Add(DictionaryControls.MenuItem("检查更新", CheckUpdateAsync));
        if (installed is not null && state.Allows(DictionaryActions.Delete))
            menu.Add(DictionaryControls.MenuItem("删除…",
                () => DictionaryControls.DeleteAsync(session, XamlRoot, installed, label)));
        var overflow = DictionaryControls.Overflow(label, menu.ToArray());
        overflow.IsEnabled = !session.Busy && session.Downloader != null;
        actions.Children.Add(overflow);
        row.Details = transfer == DictionaryTransfer.Idle ? null : transferDetails;
        if (pause == null)
            SetProgress(saved);
    }

    private void SetProgress(long bytes)
    {
        progress.Value = bytes;
        progressText.Text = string.Create(CultureInfo.CurrentCulture,
            $"已下载 {bytes / 1_000_000.0:N1} / {entry.Size / 1_000_000.0:N1} MB");
    }

    private Task CheckUpdateAsync() => session.RunAsync(async () =>
    {
        if (session.Apply(await session.Client.ListDictionariesAsync(default)))
        {
            var state = DictionaryRowState.Resolve(entry, session.FindInstalled(entry), session.InstalledHash(entry),
                DictionaryTransfer.Idle, connected: true);
            session.Report(label + (state.Allows(DictionaryActions.Update) ? "：有更新。" : "：当前目录没有更新。"));
        }
    });

    private Task ShowLicenseAsync() => session.RunAsync(async () => { await ShowTermsDialogAsync(false); });

    private async Task<bool> ShowTermsDialogAsync(bool confirm)
    {
        var verified = await ReadTermsAsync();
        if (verified.Error != DownloadError.None)
        {
            ReportDownload(verified.Error);
            return false;
        }
        var details = new StackPanel { Spacing = 8 };
        details.Children.Add(DictionaryControls.Name(new HyperlinkButton
            { Content = entry.License, NavigateUri = entry.LicenseUrl }, label + " 许可证"));
        details.Children.Add(DictionaryControls.Name(new HyperlinkButton
            { Content = entry.SourceRepository.AbsoluteUri, NavigateUri = entry.SourceRepository }, label + " 来源仓库"));
        details.Children.Add(PageChrome.Note(entry.SourceRevision));
        details.Children.Add(PageChrome.Note(entry.Attribution));
        details.Children.Add(PageChrome.Note(entry.Limitations));
        details.Children.Add(PageChrome.Note(verified.Notice ?? string.Empty));
        var fullLicense = DictionaryControls.Name(new Expander
        {
            Header = "许可证全文",
            Content = PageChrome.Note(verified.License ?? string.Empty),
        }, label + " 许可证全文");
        details.Children.Add(fullLicense);
        var scroll = new ScrollViewer { Content = details, MaxHeight = 420 };
        return await DictionaryControls.ConfirmAsync(XamlRoot, label + " · 许可证与来源",
            confirm ? "接受并下载" : string.Empty, confirm ? "取消" : "关闭", scroll);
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
            if (!await ShowTermsDialogAsync(true))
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
                new Progress<long>(SetProgress), cancelSource.Token, pauseSource.Token);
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
