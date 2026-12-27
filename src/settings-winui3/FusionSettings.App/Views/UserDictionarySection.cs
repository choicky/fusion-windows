using System;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Fusion.Settings.Dictionaries;
using Microsoft.UI.Windowing;
using Fusion.Settings.App.Services;
using Fusion.Settings.Model;
using Fusion.Settings.Presentation;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Windows.Storage.Pickers;

namespace Fusion.Settings.App.Views;

internal sealed class UserDictionarySection : ContentControl
{
    private readonly DictionaryPageSession session;
    private readonly StackPanel rows = new() { Spacing = 8 };
    private readonly Button import;

    public UserDictionarySection(DictionaryPageSession session)
    {
        this.session = session;
        import = DictionaryControls.Button("导入词库…", "导入本机拼音词库", ImportAsync);
        HorizontalContentAlignment = Microsoft.UI.Xaml.HorizontalAlignment.Stretch;
        Content = DictionaryControls.Section("自行导入的词库", import,
            PageChrome.Note(PresentationMap.DictionarySwitchHint), rows);
        Loaded += (_, _) => { session.Changed += Render; Render(); };
        Unloaded += (_, _) => session.Changed -= Render;
        Render();
    }

    private void Render()
    {
        import.IsEnabled = session.Installed != null && !session.Busy;
        rows.Children.Clear();
        if (session.Installed is not { } list)
            return;

        var userEntries = list.Entries.Where(entry => entry.IsUser && !session.IsCatalogEntry(entry.Name)).ToArray();
        if (userEntries.Length == 0)
            rows.Children.Add(PageChrome.Note("还没有自行导入的词库。"));

        foreach (var entry in userEntries)
        {
            rows.Children.Add(new UserDictionaryRow(session, entry));
        }
    }

    private Task ImportAsync() => session.RunAsync(async () =>
    {
        if ((Application.Current as App)?.MainWindow is not MainWindow window)
            return;

        var picker = new FileOpenPicker();
        picker.FileTypeFilter.Add(".dict");
        picker.FileTypeFilter.Add(".txt");
        picker.FileTypeFilter.Add(".scel");
        WinRT.Interop.InitializeWithWindow.Initialize(picker, WinRT.Interop.WindowNative.GetWindowHandle(window));
        var selected = await picker.PickMultipleFilesAsync();
        if (selected is null)
            return;
        foreach (var file in selected)
        {
            if (file.Path.Length == 0)
            {
                session.Report(file.Name + "：这个来源没有本机路径，无法导入。", InfoBarSeverity.Error);
                continue;
            }

            if (string.Equals(Path.GetExtension(file.Path), ".scel", StringComparison.OrdinalIgnoreCase))
            {
                if (!await ImportScelAsync(window, file.Path))
                    return;
            }
            else
            {
                await ImportFileAsync(file.Path, default);
            }
        }
    });

    private async Task<bool> ImportScelAsync(MainWindow window, string path)
    {
        using var stop = new CancellationTokenSource();
        var finished = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        async void Closing(AppWindowClosingEventArgs args)
        {
            // Keep the dispatcher alive until the child and both private files are gone.
            if (args.Cancel)
                return;
            args.Cancel = true;
            if (stop.IsCancellationRequested)
                return;
            stop.Cancel();
            await finished.Task;
            window.Close();
        }

        window.ClosingDuringImport += Closing;
        try
        {
            using var conversion = session.NewScelConversion();
            var status = await conversion.ConvertAsync(path, stop.Token);
            if (stop.IsCancellationRequested)
                return false;
            if (status == ScelStatus.Converted)
                await ImportFileAsync(conversion.TextPath!, stop.Token);
            else
                session.Report(Path.GetFileName(path) + (status == ScelStatus.LimitExceeded
                    ? "：文件太大，无法导入。已有词库没有改动。"
                    : "：无法转换这个搜狗词库，文件可能已损坏或格式不支持。已有词库没有改动。"), InfoBarSeverity.Error);
            return !stop.IsCancellationRequested;
        }
        catch (OperationCanceledException) when (stop.IsCancellationRequested) { return false; }
        finally
        {
            window.ClosingDuringImport -= Closing;
            finished.SetResult();
        }
    }

    private async Task ImportFileAsync(string path, CancellationToken stop)
    {
        // Await any request already sent before releasing its input file.
        var result = await session.Client.ImportDictionaryAsync(path, overwrite: false,
            enabledAfterImport: true, default);
        if (result.Status == SettingsStatus.Exists)
        {
            stop.ThrowIfCancellationRequested();
            string name = Path.GetFileNameWithoutExtension(path);
            if (!await DictionaryControls.ConfirmAsync(XamlRoot, $"已存在同名词库「{name}」。要覆盖它吗？",
                "覆盖", "跳过", cancellation: stop))
                return;
            stop.ThrowIfCancellationRequested();
            result = await session.Client.ImportDictionaryAsync(path, overwrite: true,
                enabledAfterImport: true, default);
        }
        session.ApplyImport(result, null);
    }
}
