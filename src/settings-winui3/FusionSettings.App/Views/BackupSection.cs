using System;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Fusion.Settings.App.Controls;
using Fusion.Settings.App.Services;
using Fusion.Settings.Backup;
using Fusion.Settings.Model;
using Fusion.Settings.Workspace;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Windows.Storage.Pickers;

namespace Fusion.Settings.App.Views;

internal sealed class BackupSection(SettingsWorkspace workspace, FrameworkElement owner)
{
    private const string FinishEdits = "请先保存或放弃未保存的修改。";
    private const string Warning = "恢复时输入法会停几秒，没有上屏的内容会丢失，请先打完。";
    private const string Privacy = "备份未加密，含个人词语和单独设置过的应用名称。请保存在本机，除非自行转移，否则不会上传。";
    private const string Recovery = "上次恢复没有完成。已保留恢复前的备份，请先撤销上次恢复。";

    internal void AddTo(StackPanel body)
    {
        var export = new Button { Content = "备份…" };
        var restore = new Button { Content = "恢复…" };
        export.Click += async (_, _) => await OpenAsync(true);
        restore.Click += async (_, _) => await OpenAsync(false);
        export.IsEnabled = restore.IsEnabled = workspace.IsProductionEndpoint;
        PageChrome.AddSection(body, "个人数据", Privacy,
        [
            new SettingsRow
            {
                Header = "备份个人数据",
                Description = "保存设置、学过的词和短语。词库只记录名称、已知版本和启用状态。",
                Actions = export,
            },
            new SettingsRow
            {
                Header = "从备份恢复",
                Description = "按组替换，不合并。恢复前自动备份，保留最近三份。",
                Actions = restore,
            },
        ]);
    }

    internal Task CheckRecoveryAsync() => workspace.IsProductionEndpoint
        ? OpenAsync(false, startup: true) : Task.CompletedTask;

    private ContentDialog Dialog(string title, string close, object content) => new()
    {
        Title = title,
        XamlRoot = (Application.Current as App)?.MainWindow?.Content.XamlRoot ?? owner.XamlRoot,
        RequestedTheme = owner.ActualTheme,
        Content = content,
        CloseButtonText = close,
        DefaultButton = ContentDialogButton.Close,
    };

    private static ScrollViewer Scroll(UIElement element) => new()
    {
        MaxHeight = 340,
        Content = element,
        HorizontalScrollMode = ScrollMode.Disabled,
        HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled,
    };

    private async Task OpenAsync(bool export, bool startup = false)
    {
        if (workspace.IsBusy || workspace.HasChanges)
        {
            if (!startup)
                workspace.Report(FinishEdits);
            return;
        }
        try
        {
            bool pending = PersonalData.Pending(workspace);
            if (startup && !pending)
                return;
            var data = new PersonalData(workspace);
            if (pending)
            {
                bool canKeep = await Task.Run(data.CanKeep);
                var prompt = canKeep ? "上次恢复后，输入法已正常启动。可以保留恢复后的数据，也可以撤销。" : Recovery;
                var dialog = Dialog("上次恢复", "稍后", PageChrome.Note(prompt + "\n" + Warning));
                dialog.PrimaryButtonText = "撤销上次恢复";
                if (canKeep)
                    dialog.SecondaryButtonText = "保留恢复后的数据";
                var choice = await dialog.ShowAsync();
                if (choice == ContentDialogResult.Primary)
                    await ApplyAsync(data, recover: true);
                else if (choice == ContentDialogResult.Secondary)
                    await ApplyAsync(data, keep: true);
                else
                    workspace.Report(prompt);
                return;
            }
            if ((Application.Current as App)?.MainWindow is not { } window)
                return;

            var handle = WinRT.Interop.WindowNative.GetWindowHandle(window);
            if (export)
            {
                // WinAppSDK returns a path without creating or truncating the target.
                var picker = new Microsoft.Windows.Storage.Pickers.FileSavePicker(window.AppWindow.Id)
                {
                    SuggestedFileName = "Fusion备份-" + DateTime.Now.ToString("yyyy-MM-dd-HHmm", CultureInfo.InvariantCulture),
                    DefaultFileExtension = ".zip",
                    ShowOverwritePrompt = true,
                };
                picker.FileTypeChoices.Add("ZIP", [".zip"]);
                if (await picker.PickSaveFileAsync() is not { Path: { Length: > 0 } path })
                    return;
                if (!string.Equals(Path.GetExtension(path), ".zip", StringComparison.OrdinalIgnoreCase))
                {
                    workspace.Report("请选择 ZIP 文件。");
                    return;
                }
                var confirm = Dialog("备份个人数据？", "取消", PageChrome.Note(Privacy + "\n" + path));
                confirm.PrimaryButtonText = "备份";
                if (await confirm.ShowAsync() == ContentDialogResult.Primary)
                    await ApplyAsync(data, destination: path);
            }
            else
            {
                var picker = new FileOpenPicker();
                picker.FileTypeFilter.Add(".zip");
                WinRT.Interop.InitializeWithWindow.Initialize(picker, handle);
                if (await picker.PickSingleFileAsync() is { } file && file.Path.Length > 0)
                    await PreviewAsync(data, file.Path);
            }
        }
        catch (NotSupportedException error) when (error.Message == PersonalArchive.NewerMessage)
        {
            workspace.Report(PersonalArchive.NewerMessage);
        }
        catch (Exception)
        {
            // Never pass parser errors, personal data or archive paths to diagnostics.
            workspace.Report("未能完成操作。请检查文件是否完整、版本是否兼容以及文件夹权限。");
        }
    }

    private static string Summary(PersonalArchive image)
    {
        var info = image.Info;
        string Count(string name) => image.Counts.TryGetValue(name, out var count)
            ? count?.ToString(CultureInfo.CurrentCulture) ?? "条数未知" : "无";
        string Size(string name) => info.Files.FirstOrDefault(file => file.Path == name) is { } file
            ? $"{file.Size:N0} 字节，{file.Modified.LocalDateTime:g}" : "无";
        int settings = info.Files.Count(note => PersonalFiles.Resolve(note.Path).Group == Groups.Settings);
        var quick = image.Counts.Where(pair => pair.Key == PersonalFiles.Quick ||
            pair.Key.StartsWith(PersonalFiles.Sets, StringComparison.Ordinal) && pair.Value.HasValue);
        string quickCount = image.Counts.Any(pair => pair.Key.EndsWith(".mb", StringComparison.Ordinal) && pair.Value == null)
            ? "条数未知" : quick.Sum(pair => pair.Value ?? 0).ToString(CultureInfo.CurrentCulture);
        return $"{info.Created.LocalDateTime:g} · Fusion {info.Fusion}\n" +
            $"设置文件 {settings} 个，词和短语文件 {info.Files.Length - settings} 个\n" +
            $"个人词库：{Size(PersonalFiles.Dictionary)}\n学习历史：{Size(PersonalFiles.History)}\n" +
            $"英文词：{Count(PersonalFiles.English)}，自定义短语：{Count(PersonalFiles.Custom)}，快捷短语：{quickCount}\n" +
            $"词库清单 {info.Dictionaries.Length} 项，不含词库文件。";
    }

    private async Task PreviewAsync(PersonalData data, string path, string? undoDigest = null)
    {
        // Keep exactly the validated bytes the user reviewed, even if the ZIP is replaced.
        var image = await Task.Run(() => data.Preview(path, undoDigest));
        var settings = new CheckBox { Content = "设置", IsChecked = true };
        var words = new CheckBox { Content = "学过的词和短语", IsChecked = true };
        var body = new StackPanel { Spacing = 8 };
        body.Children.Add(PageChrome.Note(Summary(image)));
        if (undoDigest != null)
            body.Children.Add(PageChrome.Note("撤销会原样写回恢复前的文件，包括当时可能损坏的内容。"));
        body.Children.Add(settings);
        body.Children.Add(words);
        body.Children.Add(PageChrome.Note("勾选的组会被完整替换，备份中没有的内容也会清除。会先自动备份当前数据。"));
        body.Children.Add(PageChrome.Note(Warning));
        var confirm = Dialog("选择要恢复的内容", "取消", Scroll(body));
        confirm.PrimaryButtonText = "确认替换";
        Groups Selected() => (settings.IsChecked == true ? Groups.Settings : 0) |
            (words.IsChecked == true ? Groups.Words : 0);
        void Changed(object sender, RoutedEventArgs args) => confirm.IsPrimaryButtonEnabled = Selected() != 0;
        settings.Click += Changed;
        words.Click += Changed;
        if (await confirm.ShowAsync() == ContentDialogResult.Primary && Selected() != 0)
            await ApplyAsync(data, image: image, groups: Selected());
    }

    private async Task ApplyAsync(PersonalData data, bool recover = false, bool keep = false, string? destination = null,
        PersonalArchive? image = null, Groups groups = Groups.Both)
    {
        if (workspace.IsBusy || workspace.HasChanges)
        {
            workspace.Report(FinishEdits);
            return;
        }
        var progress = new Progress<RestoreStep>(step =>
        {
            if (workspace.InBackup)
                workspace.Report(step switch
                {
                    RestoreStep.Stopping => "正在停止输入法…",
                    RestoreStep.Saving => "正在备份当前数据…",
                    RestoreStep.Replacing => "正在替换文件…",
                    _ => "正在启动输入法…",
                });
        });
        var result = await workspace.RunBackupAsync(() => data.Run(recover, keep, destination, image, groups, progress));
        bool loaded = destination != null || await workspace.ReloadAsync(preserveEdits: false);
        if ((Application.Current as App)?.MainWindow is MainWindow window)
            window.RefreshCurrentPage();
        bool restored = image != null && result.Status == Outcome.Done;
        string message = result.Status switch
        {
            Outcome.Done when restored => "恢复完成。恢复前的数据已自动备份，可从以下文件撤销：\n" + result.AutomaticCopy,
            Outcome.Done => "备份已保存：\n" + destination,
            Outcome.Pending => Recovery + " 请在“备份与恢复”中选择“恢复”。",
            Outcome.SaveFailed => result.SaveStatus switch
            {
                SettingsStatus.Unreachable or SettingsStatus.VersionMismatch or SettingsStatus.Busy =>
                    "未保存备份。" + SettingsWorkspace.Describe(result.SaveStatus.Value, string.Empty),
                SettingsStatus.Timeout or SettingsStatus.Indeterminate => "输入法未及时确认保存，未生成备份。请稍后重试。",
                _ => "输入法未能保存学习数据。请检查文件权限和可用空间后重试。",
            },
            Outcome.Kept => "已保留恢复后的数据。",
            Outcome.PendingStopped => "未能完成撤销，输入法已停止或未能确认启动。已保留备份，请在“备份与恢复”中选择“恢复”继续撤销。",
            Outcome.StopFailedRunning => "未能正常停止，未更改文件。输入法仍在运行。",
            Outcome.StopFailedRestarted => "未能正常停止，未更改文件。输入法已重新启动。",
            Outcome.StopFailedStopped => "未更改文件。输入法已停止或未能确认启动，请从托盘重新启动输入法。",
            Outcome.TooLarge => "当前数据的文件大小或数量超出备份限制，未替换任何文件。请检查后再试。",
            Outcome.InvalidFile => $"“{result.FileKind}”文件格式有误，无法备份。可用之前的备份恢复。",
            Outcome.StartFailed => "输入法未能重新启动，请从托盘重新启动输入法。",
            Outcome.RolledBack => recover ? "已撤销上次恢复。" : "恢复失败，已还原原来的文件并重启输入法。",
            _ => "操作没有完成。请检查文件权限、可用空间和备份格式。",
        };
        if (!loaded)
            message += "\n未能重新读取设置，请重试连接。";
        if (restored)
        {
            try
            {
                string missing = await Task.Run(() => data.Missing(image!));
                if (missing.Length != 0)
                    message += "\n本机缺少以下词库：\n" + missing;
            }
            catch (Exception) { message += "\n暂时无法核对词库，请在词库页查看。"; }
        }

        workspace.Report(result.Status == Outcome.Pending ? Recovery : "个人数据操作已结束。");
        var resultDialog = Dialog("备份与恢复", "关闭", Scroll(new TextBlock
        {
            Text = message, TextWrapping = TextWrapping.Wrap, IsTextSelectionEnabled = true,
        }));
        if (restored)
            resultDialog.PrimaryButtonText = "撤销恢复…";
        if (await resultDialog.ShowAsync() == ContentDialogResult.Primary && restored)
            await PreviewAsync(data, result.AutomaticCopy!, result.UndoDigest);
    }
}
