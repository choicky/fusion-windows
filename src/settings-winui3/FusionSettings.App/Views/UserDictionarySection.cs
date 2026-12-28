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

namespace Fusion.Settings.App.Views;

internal sealed class UserDictionarySection : ContentControl
{
    private readonly DictionaryPageSession session;
    private readonly StackPanel rows = new() { Spacing = 8 };
    private readonly Button import;
    private DictionaryList? displayed;

    public UserDictionarySection(DictionaryPageSession session, StackPanel installed)
    {
        this.session = session;
        import = DictionaryControls.Button("导入词库…", "导入本机拼音词库", ImportAsync);
        HorizontalContentAlignment = Microsoft.UI.Xaml.HorizontalAlignment.Stretch;
        installed.Children.Add(rows);
        Content = DictionaryControls.Section(PresentationMap.DictionaryInstalled, import,
            PageChrome.Note(PresentationMap.DictionarySwitchHint), installed);
        Loaded += (_, _) => { session.Changed += Render; Render(); };
        Unloaded += (_, _) => session.Changed -= Render;
        Render();
    }

    private void Render()
    {
        import.IsEnabled = session.Installed != null && !session.Busy;
        if (session.Busy && ReferenceEquals(displayed, session.Installed))
        {
            foreach (var child in rows.Children.OfType<UserDictionaryRow>())
                child.IsEnabled = !session.Busy;
            return;
        }
        displayed = session.Installed;
        rows.Children.Clear();
        if (session.Installed is not { } list)
            return;

        foreach (var entry in list.Entries.Where(item => item.IsUser))
        {
            var catalog = session.Catalog.Entries.FirstOrDefault(item =>
                string.Equals(item.Id, entry.Name, StringComparison.OrdinalIgnoreCase));
            if (catalog is null)
                rows.Children.Add(new UserDictionaryRow(session, entry));
            else
                rows.Children.Add(new CatalogDictionaryRow(session, catalog));
        }
    }

    private Task ImportAsync() => session.RunAsync(async () =>
    {
        if ((Application.Current as App)?.MainWindow is not MainWindow window)
            return;

        var picker = new Microsoft.Windows.Storage.Pickers.FileOpenPicker(window.AppWindow.Id);
        picker.FileTypeFilter.Add(".dict");
        picker.FileTypeFilter.Add(".txt");
        picker.FileTypeFilter.Add(".scel");
        var selected = await picker.PickMultipleFilesAsync();
        if (selected is null)
            return;
        foreach (var file in selected)
        {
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
