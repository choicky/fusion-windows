using System;
using System.Globalization;
using System.Threading.Tasks;
using System.Collections.Generic;
using Fusion.Settings.App.Controls;
using Fusion.Settings.App.Services;
using Fusion.Settings.Dictionaries;
using Fusion.Settings.Presentation;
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
    private DictionaryProgress? active;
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
        Loaded += (_, _) => { session.Changed += RenderState; RenderState(); };
        Unloaded += (_, _) =>
        {
            session.Changed -= RenderState;
            Follow(null);
        };
    }

    private void Follow(DictionaryProgress? next)
    {
        if (active != null)
            active.Changed -= SetProgress;
        active = next;
        if (active != null)
            active.Changed += SetProgress;
    }

    private void RenderState()
    {
        var installed = session.FindInstalled(entry);
        var transfer = session.TransferFor(entry);
        Follow(transfer == DictionaryTransfer.Active ? session.Active : null);
        var receipt = session.InstalledHash(entry);
        var state = DictionaryRowState.Resolve(entry, installed, receipt,
            transfer, session.ListAvailable, session.Busy, active?.Installing == true);
        var description = state.State switch
        {
            DictionaryState.NotInstalled when session.ListAvailable => " · 未安装",
            DictionaryState.Paused => " · 已暂停",
            DictionaryState.PendingInstall => " · " + PresentationMap.DictionaryPendingInstall,
            DictionaryState.UpdateAvailable => " · 有更新",
            _ => string.Empty,
        };
        var origin = installed is null ? string.Empty :
            receipt is null or "manual" ? "自行导入 · " : "已下载 · ";
        row.Secondary = origin + string.Create(CultureInfo.CurrentCulture,
            $"{entry.Size / 1_000_000.0:N1} MB · {entry.EntryCount:N0} 条{description}");
        actions.Children.Clear();
        void Add(DictionaryActions action, string text, Func<Task> run)
        {
            if (state.Offers(action))
                actions.Children.Add(DictionaryControls.Button(text, label + " " + text, run, state.Allows(action)));
        }

        Add(DictionaryActions.Download, "下载", () => DownloadAsync(update: false));
        Add(DictionaryActions.Pause, "暂停", () => { active?.Pause(); return Task.CompletedTask; });
        Add(DictionaryActions.Resume, "继续", () => DownloadAsync(update: installed != null));
        Add(DictionaryActions.RetryInstall, PresentationMap.DictionaryRetryInstall,
            () => DownloadAsync(update: installed != null));
        Add(DictionaryActions.Cancel, "取消", CancelAsync);
        var menu = new List<MenuFlyoutItem>
        {
            DictionaryControls.MenuItem(PresentationMap.DictionaryTerms + "…", ShowLicenseAsync, session.Downloader != null && !session.Busy),
        };
        if (state.Offers(DictionaryActions.Update))
            menu.Add(DictionaryControls.MenuItem("更新", () => DownloadAsync(update: true), state.Allows(DictionaryActions.Update)));
        if (state.Offers(DictionaryActions.CheckUpdate))
            menu.Add(DictionaryControls.MenuItem("检查更新", CheckUpdateAsync, state.Allows(DictionaryActions.CheckUpdate)));
        if (installed is not null && state.Offers(DictionaryActions.Delete))
            menu.Add(DictionaryControls.MenuItem("删除…",
                () => DictionaryControls.DeleteAsync(session, XamlRoot, installed, label,
                    "删除后如需使用，需要重新下载。"), state.Allows(DictionaryActions.Delete)));
        var overflow = DictionaryControls.Overflow(label, menu.ToArray());
        overflow.IsEnabled = !session.Busy && session.Downloader != null;
        actions.Children.Add(overflow);
        if (installed is not null && state.Offers(DictionaryActions.Toggle))
            actions.Children.Add(DictionaryControls.Toggle(session, installed, label, state.Allows(DictionaryActions.Toggle)));
        row.Details = active?.Installing == true ? PageChrome.Note("正在安装…") :
            transfer is DictionaryTransfer.Active or DictionaryTransfer.Paused ? transferDetails : null;
        SetProgress(active?.Bytes ?? session.Downloader?.GetPausedBytes(entry) ?? 0);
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
        var details = new StackPanel { Spacing = 10 };
        details.Children.Add(TermsRow(PresentationMap.DictionaryLicense, TermsLink(entry.License, entry.LicenseUrl)));
        details.Children.Add(TermsRow(PresentationMap.DictionarySource, TermsLink(entry.SourceRepository.AbsoluteUri, entry.SourceRepository)));
        details.Children.Add(TermsRow(PresentationMap.DictionarySourceRevision, TermsText(entry.SourceRevision)));
        details.Children.Add(TermsRow(PresentationMap.DictionaryAttribution, TermsText(entry.AttributionZh)));
        details.Children.Add(TermsRow(PresentationMap.DictionaryModifications, TermsText(entry.ModificationStatementZh)));
        details.Children.Add(TermsRow(PresentationMap.DictionaryLimitations, TermsText(entry.LimitationsZh)));
        details.Children.Add(TermsExpander(PresentationMap.DictionaryFullNotice, verified.Notice));
        details.Children.Add(TermsExpander(PresentationMap.DictionaryFullLicense, verified.License));
        var scroll = new ScrollViewer { Content = details, MaxHeight = 420 };
        return await DictionaryControls.ConfirmAsync(XamlRoot, label + " · " + PresentationMap.DictionaryTerms,
            confirm ? "接受并下载" : string.Empty, confirm ? "取消" : "关闭", scroll);
    }

    private static Grid TermsRow(string title, FrameworkElement value)
    {
        var row = new Grid { ColumnSpacing = 12 };
        row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(72) });
        row.ColumnDefinitions.Add(new ColumnDefinition());
        var heading = DictionaryControls.Heading(title);
        heading.VerticalAlignment = VerticalAlignment.Top;
        row.Children.Add(heading);
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetLabeledBy(value, heading);
        Grid.SetColumn(value, 1);
        row.Children.Add(value);
        return row;
    }

    private static TextBlock TermsText(string text) => new() { Text = text, TextWrapping = TextWrapping.Wrap };

    private static HyperlinkButton TermsLink(string text, Uri url) => new()
    {
        Content = TermsText(text),
        NavigateUri = url,
        Padding = new Thickness(0),
        HorizontalContentAlignment = HorizontalAlignment.Left,
    };

    private static Expander TermsExpander(string title, string? text) => new()
    {
        Header = title,
        HorizontalAlignment = HorizontalAlignment.Stretch,
        HorizontalContentAlignment = HorizontalAlignment.Stretch,
        Content = TermsText(text ?? string.Empty),
    };

    private Task CancelAsync()
    {
        if (active != null)
        {
            active.Cancel();
            return Task.CompletedTask;
        }

        return session.RunAsync(() =>
        {
            var result = session.Downloader?.CancelCached(entry) ?? DownloadError.Storage;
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

        using var transfer = new DictionaryProgress(entry.Id);
        try
        {
            session.SetActive(transfer);
            using var result = await downloader.DownloadAsync(entry,
                new Progress<long>(transfer.Report), transfer.CancelToken, transfer.PauseToken);
            if (result.Path is { } path && !transfer.CancelToken.IsCancellationRequested)
            {
                transfer.Installing = true;
                session.SetActive(transfer);
                bool overwrite = result.PendingOverwrite ?? update;
                var reply = await session.Client.ImportDictionaryAsync(path, overwrite,
                    enabledAfterImport: false, default);
                result.CompleteImport(reply.Status, overwrite);
                session.ApplyImport(reply, entry);
            }
            else
            {
                ReportDownload(result.Error == DownloadError.None ? DownloadError.Cancelled : result.Error);
            }
        }
        finally
        {
            session.SetActive(null);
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
