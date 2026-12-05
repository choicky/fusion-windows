using System;
using System.Threading.Tasks;
using Fusion.Settings.App.Services;
using Fusion.Settings.Model;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

internal static class DictionaryControls
{
    public static T Name<T>(T control, string name) where T : DependencyObject
    {
        AutomationProperties.SetName(control, name);
        return control;
    }

    public static Button Button(string label, string automationName, Func<Task> action, bool enabled = true)
    {
        var button = Name(new Button { Content = label, IsEnabled = enabled }, automationName);
        button.Click += async (_, _) => await action();
        return button;
    }

    public static ToggleSwitch Toggle(DictionaryPageSession session, DictionaryEntry entry, string label)
    {
        var toggle = Name(new ToggleSwitch
        {
            IsOn = entry.Enabled,
            OnContent = "已启用",
            OffContent = "已停用",
        }, label + " 启用");
        toggle.Toggled += async (_, _) =>
        {
            bool enabled = toggle.IsOn;
            await session.RunAsync(async () =>
            {
                var result = await session.Client.SetDictionaryEnabledAsync(entry.Name, enabled, default);
                session.Apply(result, label + (enabled ? "：已启用。" : "：已停用。"));
            });
        };
        return toggle;
    }

    // The section can recreate the clicked row as soon as RunAsync marks it busy.
    public static Task DeleteAsync(DictionaryPageSession session, XamlRoot? root, DictionaryEntry entry,
        string label) => session.RunAsync(async () =>
    {
        if (!await ConfirmAsync(root, $"删除词库「{label}」？", "删除", "取消"))
            return;
        session.Apply(await session.Client.DeleteDictionaryAsync(entry.Name, default), $"已删除 {label}。");
    });

    public static async Task<bool> ConfirmAsync(XamlRoot? root, string title, string primary,
        string close, object? content = null)
    {
        if (root is null)
            return false;
        var dialog = new ContentDialog
        {
            XamlRoot = root,
            Title = title,
            Content = content,
            PrimaryButtonText = primary,
            CloseButtonText = close,
            DefaultButton = ContentDialogButton.Close,
        };
        return await dialog.ShowAsync() == ContentDialogResult.Primary;
    }

    public static FrameworkElement Section(string title, params FrameworkElement[] content)
    {
        var panel = new StackPanel();
        PageChrome.AddSection(panel, title, null, content);
        return panel;
    }
}
