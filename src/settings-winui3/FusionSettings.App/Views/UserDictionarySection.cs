using System;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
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
        if ((Application.Current as App)?.MainWindow is not { } window)
            return;

        var picker = new FileOpenPicker();
        picker.FileTypeFilter.Add(".dict");
        picker.FileTypeFilter.Add(".txt");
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

            var result = await session.Client.ImportDictionaryAsync(file.Path, overwrite: false,
                enabledAfterImport: true, default);
            if (result.Status == SettingsStatus.Exists)
            {
                string name = Path.GetFileNameWithoutExtension(file.Name);
                if (!await DictionaryControls.ConfirmAsync(XamlRoot, $"已存在同名词库「{name}」。要覆盖它吗？",
                    "覆盖", "跳过"))
                    continue;
                result = await session.Client.ImportDictionaryAsync(file.Path, overwrite: true,
                    enabledAfterImport: true, default);
            }
            session.ApplyImport(result, null);
        }
    });
}
