using System;
using System.Collections.Generic;
using System.IO;
using System.Threading.Tasks;
using Fusion.Settings.Client;
using Fusion.Settings.Model;
using Fusion.Settings.Presentation;
using Fusion.Settings.Workspace;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

internal sealed class LearnedWordsPage : SettingsPageBase
{
    internal const string PageTag = "learned-words";
    private const uint PageSize = 25;
    private readonly TextBox search = new() { PlaceholderText = "输入汉字或拼音查找", MinWidth = 180 };
    private readonly TextBlock count = new();
    private readonly TextBlock notice = new() { TextWrapping = TextWrapping.Wrap };
    private readonly StackPanel rows = new() { Spacing = 6 };
    private readonly Button remove = new() { Content = "删除所选", IsEnabled = false };
    private readonly Button previous = new() { Content = "上一页" };
    private readonly Button next = new() { Content = "下一页" };
    private readonly List<LearnedWord> selected = [];
    private SettingsClient client = null!;
    private uint offset;
    private ulong revision;
    private string filter = "";

    protected override UIElement BuildContent()
    {
        client = new SettingsClient(Workspace.Endpoint);
        var page = PageChrome.Create(PresentationMap.LearnedWords,
            "修改立即生效。自定义短语有固定的编码和位置，中英混输学到的英文词也单独保存。", out var body);
        var query = new Grid { ColumnSpacing = 8 };
        query.ColumnDefinitions.Add(new ColumnDefinition());
        query.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        var find = new Button { Content = "查找" };
        Grid.SetColumn(find, 1);
        query.Children.Add(search);
        query.Children.Add(find);
        body.Children.Add(query);
        find.Click += async (_, _) => await SearchAsync();
        search.KeyDown += async (_, args) =>
        {
            if (args.Key == Windows.System.VirtualKey.Enter)
            {
                args.Handled = true;
                await SearchAsync();
            }
        };
        var add = new Button { Content = "添加词" };
        add.Click += async (_, _) => await EditAsync(null);
        remove.Click += async (_, _) => await RemoveAsync();
        var export = new Button { Content = "导出全部…" };
        export.Click += async (_, _) => await ExportAsync();
        body.Children.Add(new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8,
            Children = { add, remove, export } });
        body.Children.Add(notice);
        previous.Click += async (_, _) => await LoadAsync(offset - PageSize);
        next.Click += async (_, _) => await LoadAsync(offset + PageSize);
        count.VerticalAlignment = VerticalAlignment.Center;
        body.Children.Add(new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8,
            Children = { previous, next, count } });
        body.Children.Add(rows);
        page.Loaded += async (_, _) => await SearchAsync();
        return page;
    }

    // Independent of configuration drafts. Re-entering this page creates a fresh view.
    protected override bool CanRefresh => Content is null;

    private Task SearchAsync()
    {
        filter = search.Text.Trim();
        return LoadAsync(0, fresh: true);
    }

    private Task LoadAsync(uint start, bool fresh = false) =>
        Workspace.RunWordOperationAsync(() => ReadAsync(start, fresh ? 0 : revision, ""));

    private async Task ReadAsync(uint start, ulong cursor, string message)
    {
        selected.Clear();
        remove.IsEnabled = previous.IsEnabled = next.IsEnabled = false;
        rows.Children.Clear();
        count.Text = "";
        notice.Text = message;
        var result = await client.SearchWordsAsync(filter, start, PageSize, cursor);
        if (!result.IsOk)
        {
            notice.Text = message + Failure(result);
            return;
        }
        var page = result.Value!;
        offset = start;
        revision = page.Revision;
        previous.IsEnabled = start > 0;
        next.IsEnabled = start + page.Rows.Count < page.Total;
        count.Text = page.Total == 0 ? (filter.Length == 0 ? "还没有学过的词。" : "没有找到匹配的词。")
            : $"第 {start + 1}–{start + page.Rows.Count} 个，共 {page.Total} 个";
        foreach (var entry in page.Rows)
        {
            var row = new Grid { ColumnSpacing = 8 };
            row.ColumnDefinitions.Add(new ColumnDefinition());
            row.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            var mark = new CheckBox { Content = new TextBlock { Text = entry.Word + "　" + entry.Reading,
                TextWrapping = TextWrapping.Wrap } };
            mark.Click += (_, _) =>
            {
                if (mark.IsChecked == true) selected.Add(entry);
                else selected.Remove(entry);
                remove.IsEnabled = selected.Count != 0;
            };
            var change = new Button { Content = "改拼音" };
            change.Click += async (_, _) => await EditAsync(entry);
            Grid.SetColumn(change, 1);
            row.Children.Add(mark);
            row.Children.Add(change);
            rows.Children.Add(row);
        }
    }

    private async Task EditAsync(LearnedWord? original)
    {
        var word = new TextBox { Header = "词", Text = original?.Word ?? "", IsReadOnly = original != null };
        var reading = new TextBox { Header = "全拼，用英文单引号分隔音节", Text = original?.Reading ?? "",
            PlaceholderText = "例如 pin'yin" };
        var dialog = new ContentDialog
        {
            XamlRoot = XamlRoot, RequestedTheme = ActualTheme,
            Title = original == null ? "添加词" : "改拼音",
            Content = new StackPanel { Spacing = 12, Children = { word, reading } },
            PrimaryButtonText = "确定", CloseButtonText = "取消",
        };
        if (await dialog.ShowAsync() != ContentDialogResult.Primary) return;
        await Workspace.RunWordOperationAsync(async () =>
        {
            var result = original == null
                ? await client.EditWordAsync(WordAction.Add, new(reading.Text, word.Text))
                : await client.EditWordAsync(WordAction.Change, original, reading.Text);
            await ReadAsync(0, 0, result.IsOk ? "已保存。" : Failure(result));
        });
    }

    private async Task RemoveAsync()
    {
        var dialog = new ContentDialog
        {
            XamlRoot = XamlRoot, RequestedTheme = ActualTheme,
            Title = $"删除选中的 {selected.Count} 个词？",
            Content = "同时清除对应读音的使用记录。系统词库中的词仍可能出现。",
            PrimaryButtonText = "删除", CloseButtonText = "取消", DefaultButton = ContentDialogButton.Close,
        };
        if (await dialog.ShowAsync() != ContentDialogResult.Primary) return;
        await Workspace.RunWordOperationAsync(async () =>
        {
            int done = 0;
            string error = "";
            foreach (var entry in selected)
            {
                var result = await client.EditWordAsync(WordAction.Remove, entry);
                if (!result.IsOk)
                {
                    error = Failure(result);
                    break;
                }
                done++;
            }
            await ReadAsync(0, 0, $"已确认删除 {done} 个词。" + error);
        });
    }

    private async Task ExportAsync()
    {
        if ((Application.Current as App)?.MainWindow is not { } window) return;
        try
        {
            var picker = new Microsoft.Windows.Storage.Pickers.FileSavePicker(window.AppWindow.Id)
            {
                SuggestedFileName = PresentationMap.LearnedWords, DefaultFileExtension = ".txt",
                ShowOverwritePrompt = true,
            };
            picker.FileTypeChoices.Add("文本文件", [".txt"]);
            if (await picker.PickSaveFileAsync() is not { Path: { Length: > 0 } path }) return;
            if (!string.Equals(Path.GetExtension(path), ".txt", StringComparison.OrdinalIgnoreCase))
            {
                notice.Text = "请选择文本文件（.txt）。";
                return;
            }
            await Workspace.RunWordOperationAsync(async () =>
            {
                var result = await client.ExportWordsAsync(path);
                notice.Text = result.IsOk ? $"已导出 {result.Value} 个词。" : Failure(result);
            });
        }
        catch (Exception) { notice.Text = "未能导出，请检查保存位置和写入权限。"; }
    }

    private static string Failure<T>(SettingsResult<T> result) => (result.Status, result.Error) switch
    {
        (SettingsStatus.Conflict, _) => "词表已变化，请重新查找。",
        (SettingsStatus.Exists, _) => "这个词和读音已经存在。",
        (SettingsStatus.Invalid, "reading") => "拼音无效，请用小写全拼，音节之间用英文单引号分隔。",
        (SettingsStatus.Invalid, "word") => "词的内容无效，请检查长度和特殊字符。",
        (SettingsStatus.Invalid, "length") => "输入内容太长，请缩短后再试。",
        (SettingsStatus.Error, "dictionary") => "个人词库保存失败，修改未生效。",
        (SettingsStatus.Error, "history") => "使用记录保存失败，已撤销修改。",
        (SettingsStatus.Error, "rollback") => "保存失败，未能恢复原文件。请先备份个人数据。",
        (SettingsStatus.Error, "export") => "无法写入文本文件，请检查保存位置和写入权限。",
        (SettingsStatus.Error, _) => "未能处理个人词库，请稍后再试。",
        _ => SettingsWorkspace.Describe(result.Status, string.Empty),
    };
}
