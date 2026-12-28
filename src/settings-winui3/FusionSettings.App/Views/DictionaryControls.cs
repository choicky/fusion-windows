using System;
using System.Threading.Tasks;
using Fusion.Settings.App.Services;
using Fusion.Settings.Model;
using Fusion.Settings.Presentation;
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

    public static ToggleSwitch Toggle(DictionaryPageSession session, DictionaryEntry entry, string label, bool usable = true)
    {
        var toggle = Name(new ToggleSwitch
        {
            IsOn = entry.Enabled,
            IsEnabled = usable,
            OnContent = null,
            OffContent = null,
            MinWidth = 0,
        }, label + " 启用");
        if (!usable)
            return toggle;
        toggle.Toggled += async (_, _) =>
        {
            if (!toggle.IsEnabled || toggle.IsOn == entry.Enabled)
                return;
            bool enabled = toggle.IsOn;
            await session.RunAsync(async () =>
            {
                var result = await session.Client.SetDictionaryEnabledAsync(entry.Name, enabled, default);
                var feedback = PresentationMap.DictionarySwitchResult(label, enabled, result.Status, result.Error);
                // A failed request can leave our previous list stale. Never replay the switch.
                var current = result.IsOk ? result : await session.Client.ListDictionariesAsync(default);
                if (current.IsOk)
                    session.Apply(current);
                session.Report(feedback.Message, feedback.Success ? InfoBarSeverity.Success : InfoBarSeverity.Error);
            });
        };
        return toggle;
    }

    // The section can recreate the clicked row as soon as RunAsync marks it busy.
    public static Task DeleteAsync(DictionaryPageSession session, XamlRoot? root, DictionaryEntry entry,
        string label, string description) => session.RunAsync(async () =>
    {
        var body = new TextBlock { Text = description, TextWrapping = TextWrapping.Wrap };
        if (!await ConfirmAsync(root, $"删除词库「{label}」？", "删除", "取消", body))
            return;
        session.Apply(await session.Client.DeleteDictionaryAsync(entry.Name, default), $"已删除 {label}。");
    });

    public static async Task<bool> ConfirmAsync(XamlRoot? root, string title, string primary,
        string close, object? content = null, System.Threading.CancellationToken cancellation = default)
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
        using var registration = cancellation.Register(dialog.Hide);
        return await dialog.ShowAsync() == ContentDialogResult.Primary;
    }

    public static Button Overflow(string label, params MenuFlyoutItem[] items)
    {
        var menu = new MenuFlyout();
        foreach (var item in items)
            menu.Items.Add(item);
        return Name(new Button { Content = "⋯", Flyout = menu }, label + " 更多操作");
    }

    public static MenuFlyoutItem MenuItem(string text, Func<Task> action, bool enabled = true)
    {
        var item = new MenuFlyoutItem { Text = text, IsEnabled = enabled };
        item.Click += async (_, _) => await action();
        return item;
    }

    public static FrameworkElement Section(string title, params FrameworkElement[] content) =>
        Section(title, null, content);

    public static FrameworkElement Section(string title, Button? headerAction, params FrameworkElement[] content)
    {
        var panel = new StackPanel { Spacing = 8 };
        var header = new Grid { ColumnSpacing = 12 };
        header.ColumnDefinitions.Add(new ColumnDefinition());
        header.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        header.Children.Add(Heading(title, "SubtitleTextBlockStyle"));
        if (headerAction != null)
        {
            Grid.SetColumn(headerAction, 1);
            header.Children.Add(headerAction);
        }
        panel.Children.Add(header);
        foreach (var item in content)
            panel.Children.Add(item);
        return panel;
    }

    public static TextBlock Heading(string label, string style = "BodyStrongTextBlockStyle") => new()
    {
        Text = label,
        TextWrapping = TextWrapping.Wrap,
        Style = (Style)Application.Current.Resources[style],
        VerticalAlignment = VerticalAlignment.Center,
    };
}
