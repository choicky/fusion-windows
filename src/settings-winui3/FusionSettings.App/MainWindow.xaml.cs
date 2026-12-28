using Fusion.Settings.Presentation;
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using Fusion.Settings.App.Controls;
using Fusion.Settings.App.Services;
using Fusion.Settings.App.Views;
using Fusion.Settings.Workspace;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation.Peers;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Windows.Graphics;

namespace Fusion.Settings.App;

/// <summary>
/// The settings window: a stable navigation area, a readable content column, and one
/// save bar that always shows what is pending, what the last save did, and how to recover.
/// </summary>
public sealed partial class MainWindow : Window
{
    // The size this window opens at, and the smallest it may be dragged to, in effective
    // pixels. The framework default is much wider than this layout uses: measured at 150%
    // on a 3840x2160 display it opened at 1920x1025, while the navigation pane is 240 wide
    // and the content column is capped at 880 — nearly 40% of the window was empty. 1080
    // wide leaves the column its own room and no empty band. The minimum is not the point
    // where the layout breaks (that is lower): it is the point below which the option
    // labels, their controls and the save bar start wrapping into something harder to read
    // than the same content in a slightly wider window.
    private const double DefaultWidth = 1080;
    private const double DefaultHeight = 800;
    private const double MinimumWidth = 880;
    private const double MinimumHeight = 560;

    private readonly SettingsWorkspace _workspace;
    private DictionaryPageSession? _dictionaries;
    private bool _initialised;
    private string? _currentTag;
    private bool _closeDialogOpen;
    internal event Action<AppWindowClosingEventArgs>? ClosingDuringImport;

    public MainWindow(SettingsWorkspace workspace)
    {
        _workspace = workspace;
        InitializeComponent();

        Title = "Fusion 设置";
        StatusLine.Text = "正在连接输入法后台…";

        Trace.Write("mainwindow ctor");
        _workspace.PropertyChanged += OnWorkspaceChanged;
        AppWindow.Closing += OnClosing;
        Activated += OnFirstActivated;
    }

    /// <summary>
    /// Sizes the window once, before the first paint. Both figures are given in effective
    /// pixels and converted with the display's scaling, because <c>AppWindow</c> works in
    /// physical ones — an unconverted 1080 is 720 effective at 150%. The scaling comes from
    /// the window's own handle rather than from <c>Content.XamlRoot</c>: at the first
    /// activation the content has no XamlRoot yet and its scale reads 1.0, which is how the
    /// first version of this sized the window to 720x533 effective on this display.
    /// </summary>
    private void ApplyWindowSize()
    {
        var scale = 1.0;
        var hwnd = WinRT.Interop.WindowNative.GetWindowHandle(this);
        var dpi = hwnd == IntPtr.Zero ? 0u : GetDpiForWindow(hwnd);
        if (dpi != 0)
        {
            scale = dpi / 96.0;
        }

        // The window must stay resizable; this only sets where dragging stops. A presenter
        // that is not the overlapped one (a full-screen or compact one, never used here)
        // has no such property, and the size below still applies.
        if (AppWindow.Presenter is OverlappedPresenter presenter)
        {
            presenter.PreferredMinimumWidth = (int)Math.Round(MinimumWidth * scale);
            presenter.PreferredMinimumHeight = (int)Math.Round(MinimumHeight * scale);
        }

        AppWindow.Resize(new SizeInt32(
            (int)Math.Round(DefaultWidth * scale),
            (int)Math.Round(DefaultHeight * scale)));
        Trace.Write($"window size {AppWindow.Size.Width}x{AppWindow.Size.Height} dpi={dpi}");
    }

    [DllImport("user32.dll")]
    private static extern uint GetDpiForWindow(IntPtr hwnd);

    private async void OnFirstActivated(object sender, WindowActivatedEventArgs args)
    {
        if (_initialised)
        {
            return;
        }

        _initialised = true;
        Trace.Write("activated");
        ApplyWindowSize();

        // Selecting the first item shows the page, so the window is never empty while the
        // Host is contacted; the load then fills it in.
        Navigation.SelectedItem = Navigation.MenuItems[0];

        Trace.Write("load begin");
        if (await _workspace.InitializeAsync().ConfigureAwait(true))
        {
            await _workspace.ReloadApplicationsAsync();
            await _workspace.ReloadOutputAsync();
        }
        Trace.Write("load end");
        await new BackupSection(_workspace, PageHost).CheckRecoveryAsync();
        RefreshCurrentPage();
        UpdateStatus();
    }

    private void OnNavigationSelectionChanged(NavigationView sender, NavigationViewSelectionChangedEventArgs args)
    {
        if (args.SelectedItem is NavigationViewItem item && item.Tag is string tag)
        {
            Navigate(tag);
        }
    }

    private void OnNavigationBackRequested(NavigationView sender, NavigationViewBackRequestedEventArgs args)
    {
        if (_currentTag is InputPage.FuzzyTag or ApplicationsPage.PageTag)
            Navigate("input");
        else if (_currentTag is LearnedWordsPage.PageTag or DictionariesPage.DownloadTag)
            Navigate("dictionaries");
        else if (_currentTag is "punctuation" or CustomPhrasesPage.PageTag or QuickPhrasesPage.PageTag)
            Navigate("phrases");
    }

    private void Navigate(string tag)
    {
        if (PageHost is null)
        {
            return;
        }

        // A page can link to another one (the external-tool row for 词库管理 does), so the
        // left navigation follows: selecting the item runs this method again with the tag
        // already current, and the guard below then decides whether to rebuild.
        if (Navigation.SelectedItem is NavigationViewItem { Tag: string selected } && selected != tag)
        {
            foreach (var item in Navigation.MenuItems)
            {
                if (item is NavigationViewItem entry && entry.Tag is string candidate && candidate == tag)
                {
                    Navigation.SelectedItem = entry;
                    return;
                }
            }
        }

        if (_currentTag == tag && PageHost.Content is SettingsPageBase)
        {
            return;
        }

        _workspace.ClearDictionaryNotice();
        _currentTag = tag;
        bool secondLevel = tag is InputPage.FuzzyTag or ApplicationsPage.PageTag or "punctuation" or CustomPhrasesPage.PageTag
            or QuickPhrasesPage.PageTag or LearnedWordsPage.PageTag or DictionariesPage.DownloadTag;
        Navigation.IsBackEnabled = secondLevel;
        Navigation.IsBackButtonVisible = secondLevel ? NavigationViewBackButtonVisible.Visible :
            NavigationViewBackButtonVisible.Collapsed;

        // Navigation never discards edits: the draft lives in the workspace, not in a page.
        // Deferred to the dispatcher so the page is built after the current layout pass.
        DispatcherQueue.TryEnqueue(async () =>
        {
            if (tag == ApplicationsPage.PageTag && _currentTag == tag && !_workspace.HasChanges)
                await _workspace.ReloadApplicationsAsync();
            if (_currentTag != tag)
            {
                return;
            }

            Trace.Write("navigate " + tag);
            var page = tag switch
            {
                "appearance" => new AppearancePage(),
                "mixed" => new MixedInputPage(),
                "auxiliary" => new AuxiliaryFilterPage(),
                "phrases" => new PhrasesPage(),
                "keys" => new ShortcutsPage(),
                ApplicationsPage.PageTag => new ApplicationsPage(),
                InputPage.FuzzyTag => new FuzzyPage(),
                "dictionaries" or DictionariesPage.DownloadTag => new DictionariesPage(
                    _dictionaries ??= new DictionaryPageSession(_workspace.Endpoint, message =>
                    {
                        if (PageHost.Content is DictionariesPage && !_workspace.IsBusy)
                            _workspace.Report(message, dictionaryResult: true);
                    }), tag == DictionariesPage.DownloadTag),
                LearnedWordsPage.PageTag => new LearnedWordsPage(),
                "punctuation" => new PunctuationPage(),
                CustomPhrasesPage.PageTag => new CustomPhrasesPage(),
                QuickPhrasesPage.PageTag => new QuickPhrasesPage(),
                PresentationMap.PageBackup => new BackupPage(),
                "about" => new AboutPage(),
                _ => (SettingsPageBase)new InputPage(),
            };

            page.NavigateRequested = Navigate;
            page.Initialize(_workspace);
            PageHost.Content = page;
            UpdateStatus();
            Trace.Write("navigated " + tag);
        });
    }

    private void OnWorkspaceChanged(object? sender, PropertyChangedEventArgs e)
    {
        switch (e.PropertyName)
        {
            case nameof(SettingsWorkspace.StatusText):
            case nameof(SettingsWorkspace.IsBusy):
            case nameof(SettingsWorkspace.HasChanges):
            case nameof(SettingsWorkspace.SaveSummary):
            case nameof(SettingsWorkspace.StatusNotice):
            case nameof(SettingsWorkspace.IsLoaded):
            case nameof(SettingsWorkspace.IsConnected):
            case nameof(SettingsWorkspace.NeedsRetry):
            case nameof(SettingsWorkspace.IsWaitingForHost):
                UpdateStatus();
                break;
        }
    }

    private void UpdateStatus()
    {
        var waiting = _workspace.IsWaitingForHost;
        var connection = _workspace.IsConnected ? "输入法后台：已连接" : "输入法后台：未连接";
        var count = _workspace.PendingChangeCount;
        var saveState = count > 0 ? PresentationMap.PendingSettings(count)
            : _workspace.SaveConfirmed ? PresentationMap.SettingsSaved : string.Empty;
        StatusLine.Text = saveState.Length == 0 ? connection : connection + " · " + saveState;

        var summary = _workspace.StatusLineNotice;
        var announce = summary.Length > 0 && SaveLine.Text != summary;
        SaveLine.Text = summary;
        SaveLine.Visibility = string.IsNullOrEmpty(summary) ? Visibility.Collapsed : Visibility.Visible;

        if (announce && AutomationPeer.ListenerExists(AutomationEvents.LiveRegionChanged))
            FrameworkElementAutomationPeer.CreatePeerForElement(SaveLine)?.RaiseAutomationEvent(
                AutomationEvents.LiveRegionChanged);

        var idle = !_workspace.IsBusy;
        var canSave = _workspace.HasChanges && idle;
        SaveButton.IsEnabled = canSave;
        DiscardButton.IsEnabled = canSave;

        // While a save waits for the Host, the one action left is to stop waiting. It does not
        // discard anything: the edit stays unsaved, and the draft is what the window shows.
        SaveButton.Visibility = waiting ? Visibility.Collapsed : Visibility.Visible;
        StopWaitButton.Visibility = waiting ? Visibility.Visible : Visibility.Collapsed;
        StopWaitButton.IsEnabled = waiting;

        // Editing is disabled while an operation owns the Host, so nothing can change under a
        // request that has already been captured.
        PageHost.IsEnabled = _workspace.CanEdit;
        Navigation.IsEnabled = !_workspace.InBackup && !_workspace.EditingWords;

        // Retry is offered whenever the Host is not answering — before the first load and after
        // a connection lost mid-session. The workspace decides whether it creates or preserves
        // the drafts; the button is the same either way.
        RetryButton.Visibility = _workspace.NeedsRetry ? Visibility.Visible : Visibility.Collapsed;
        RetryButton.IsEnabled = idle;

        // Reload is only useful once there is state to reload; before that the retry is the action.
        ReloadButton.Visibility = _workspace.IsLoaded ? Visibility.Visible : Visibility.Collapsed;
        ReloadButton.IsEnabled = idle;

    }

    private async void OnSaveClick(object sender, RoutedEventArgs e)
    {
        // A focused text field commits on lost focus; commit it explicitly first so Save sees
        // what the user typed rather than the previous value.
        CommitPendingInput();

        bool confirmRewrite = _workspace.CustomPhrases is { HasChanges: true, Noncanonical: true,
                                                                  RequiresReload: false };
        if (confirmRewrite)
        {
            var dialog = new ContentDialog
            {
                XamlRoot = PageHost.XamlRoot,
                Title = PresentationMap.CustomPhraseConfirmRewrite,
                Content = PageChrome.Note(PresentationMap.CustomPhraseRewriteWarning),
                PrimaryButtonText = PresentationMap.CustomPhraseSaveRewrite,
                CloseButtonText = PresentationMap.CustomPhraseCancel,
                DefaultButton = ContentDialogButton.Close,
            };
            if (await dialog.ShowAsync() != ContentDialogResult.Primary)
                return;
        }

        // Only unreadable lines would be lost, so that is the one save the user is asked about;
        // a formatting-only difference is a one-line note on the page.
        bool confirmSkipLoss = false;
        if (_workspace.QuickPhrases is { HasChanges: true, RequiresReload: false, SkippedLines: > 0 } quickPhrases)
        {
            confirmSkipLoss = true;
            var dialog = new ContentDialog
            {
                XamlRoot = PageHost.XamlRoot,
                Title = PresentationMap.QuickPhraseConfirmLossTitle,
                Content = PageChrome.Note(PresentationMap.QuickPhraseSkippedWarning(quickPhrases.SkippedLines)),
                PrimaryButtonText = PresentationMap.QuickPhraseSaveAndDrop,
                CloseButtonText = PresentationMap.QuickPhraseCancel,
                DefaultButton = ContentDialogButton.Close,
            };
            if (await dialog.ShowAsync() != ContentDialogResult.Primary)
                return;
        }

        await _workspace.SaveWithCustomPhraseConfirmationAsync(confirmRewrite, confirmSkipLoss)
            .ConfigureAwait(true);
        UpdateStatus();
        RefreshCurrentPage();
    }

    private void OnStopWaitClick(object sender, RoutedEventArgs e)
    {
        // Stops the retries; a request already sent still finishes and reports itself. The edit
        // remains unsaved, which is what the status line then says.
        _workspace.StopWaiting();
        UpdateStatus();
    }

    private void OnDiscardClick(object sender, RoutedEventArgs e)
    {
        CommitPendingInput();
        _workspace.Discard();
        UpdateStatus();
        RefreshCurrentPage();
    }

    private async void OnRetryClick(object sender, RoutedEventArgs e)
    {
        // Reconnect through the workspace, which preserves pending edits when drafts exist and
        // creates them when the first load never succeeded.
        if (await _workspace.RetryAsync().ConfigureAwait(true))
        {
            if (_workspace.Applications is null)
                await _workspace.ReloadApplicationsAsync();
            if (_workspace.Output is null)
                await _workspace.ReloadOutputAsync();
        }
        UpdateStatus();
        RefreshCurrentPage();
    }

    private async void OnReloadClick(object sender, RoutedEventArgs e)
    {
        // The question below is "would this discard anything?", so the focused field has to be
        // committed before it is asked; otherwise an edit that only exists in the control is
        // discarded without ever being counted.
        CommitPendingInput();

        if (_workspace.HasChanges)
        {
            var dialog = new ContentDialog
            {
                XamlRoot = PageHost.XamlRoot,
                Title = "重新加载会丢弃未保存的修改",
                Content = "要继续吗？",
                PrimaryButtonText = "丢弃并重新加载",
                CloseButtonText = "取消",
                DefaultButton = ContentDialogButton.Close,
            };

            if (await dialog.ShowAsync() != ContentDialogResult.Primary)
            {
                return;
            }

            _workspace.Discard();
        }

        await _workspace.ReloadAsync(preserveEdits: false).ConfigureAwait(true);
        if (PageHost.Content is DictionariesPage dictionaries && _workspace.IsConnected)
            await dictionaries.ReloadDictionariesAsync();
        UpdateStatus();
        RefreshCurrentPage();
    }

    /// <summary>
    /// Commits whatever is still sitting in a control, and reports whether it all landed.
    /// </summary>
    /// <remarks>
    /// Moving focus is the ordinary way a text field commits, so it is tried first. It is not
    /// enough on its own: the move can fail, and a caught failure proves nothing about whether
    /// the text reached the draft. The controls are therefore asked directly afterwards, which
    /// is what makes "edit and close" behave like "edit, tab away, close".
    /// </remarks>
    private bool CommitPendingInput()
    {
        if (PageHost.XamlRoot is null || PageHost.Content is null)
        {
            return true;
        }

        if (FocusManager.GetFocusedElement(PageHost.XamlRoot) is not null)
        {
            try
            {
                // The desktop overload needs an explicit search root; the bare overload throws in a
                // WinUI Desktop app and takes the window down with it.
                FocusManager.TryMoveFocus(
                    FocusNavigationDirection.Next,
                    new FindNextElementOptions { SearchRoot = PageHost });
            }
            catch (Exception exception)
            {
                // Moving focus is a convenience; the direct commit below is what has to work.
                Trace.WriteFailure("commit focus failed", exception);
            }
        }

        var committed = PendingEdit.CommitAll(PageHost);
        if (!committed)
        {
            Trace.Write("commit refused: a control kept its edit");
        }

        return committed;
    }

    internal void RefreshCurrentPage()
    {
        if (PageHost.Content is SettingsPageBase page)
        {
            page.Refresh();
        }
    }

    /// <summary>
    /// Closing with unsaved edits asks first, once. The draft survives navigation, so closing
    /// the window is the only way to lose work without being asked.
    /// </summary>
    private async void OnClosing(Microsoft.UI.Windowing.AppWindow sender,
                                 Microsoft.UI.Windowing.AppWindowClosingEventArgs args)
    {
        // Finish private file cleanup before opening a possible unsaved-edits dialog.
        ClosingDuringImport?.Invoke(args);
        if (args.Cancel)
            return;

        // A save is waiting for the Host to be free. Closing stops the wait rather than refusing
        // the close; a request already sent is awaited, because abandoning it would leave the
        // Host performing a write whose outcome nobody recorded.
        if (_workspace.IsWaitingForHost)
        {
            args.Cancel = true;
            _workspace.StopWaiting();
            await _workspace.WhenIdleAsync();
            Close();
            return;
        }

        // An operation is reading the drafts right now. Discarding them under it would change the
        // state a request already in flight is being reconciled against, so the close is refused
        // rather than raced — and the reason is shown instead of a dialog that cannot be honoured.
        if (_workspace.IsBusy)
        {
            args.Cancel = true;
            _workspace.Report("正在与输入法后台通信，请等这次操作结束后再关闭窗口。");
            return;
        }

        // The focused field may hold the last edit, and it only reaches the draft when it is
        // committed. Ask before deciding whether the window is dirty.
        CommitPendingInput();

        if (!_workspace.HasChanges)
        {
            return;
        }

        args.Cancel = true;

        // A second close request while the dialog is open must not stack another dialog.
        if (_closeDialogOpen)
        {
            return;
        }

        _closeDialogOpen = true;
        try
        {
            var dialog = new ContentDialog
            {
                XamlRoot = PageHost.XamlRoot,
                Title = "还有未保存的修改",
                Content = "关闭窗口会丢弃这些修改。要保存后再关闭吗？",
                PrimaryButtonText = "保存并关闭",
                SecondaryButtonText = "放弃并关闭",
                CloseButtonText = "取消",
                DefaultButton = ContentDialogButton.Close,
            };

            var result = await dialog.ShowAsync();
            if (result == ContentDialogResult.Primary)
            {
                // Nothing was typed while the dialog was up, but a control can still hold an
                // uncommitted edit that the save would otherwise miss.
                CommitPendingInput();
                await _workspace.SaveAsync().ConfigureAwait(true);
                if (_workspace.HasChanges)
                {
                    // The save did not take; keep the window open rather than lose the edits.
                    UpdateStatus();
                    return;
                }
            }
            else if (result == ContentDialogResult.None)
            {
                return;
            }

            // Cancel returns above; both remaining answers close, and only one of them discards.
            _workspace.Discard();
            Close();
        }
        finally
        {
            _closeDialogOpen = false;
        }
    }
}
