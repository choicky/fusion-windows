using System;
using System.Linq;
using System.Threading.Tasks;
using Fusion.Settings.App.Controls;
using Fusion.Settings.Workspace;
using Fusion.Settings.Presentation;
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
            OnContent = "开",
            OffContent = "关",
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
        string label, string description) => session.RunAsync(async () =>
    {
        var body = new TextBlock { Text = description, TextWrapping = TextWrapping.Wrap };
        if (!await ConfirmAsync(root, $"删除词库「{label}」？", "删除", "取消", body))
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

    public static SettingsRow ConfigurationRow(SettingsWorkspace workspace, string key,
        string description, string secondary = "")
    {
        var title = PresentationMap.FindPinyin(key)!.Label;
        var target = workspace.CurrentTarget;
        var draft = workspace.DraftFor(target);
        var snapshot = workspace.SnapshotFor(target);
        var row = new SettingsRow { Header = title, Description = description, Secondary = secondary };
        var toggle = Name(new ToggleSwitch { OnContent = "开", OffContent = "关" }, title);
        toggle.IsEnabled = draft is not null && snapshot is { Types.Count: > 0 } &&
            snapshot.Types[0].Options.Any(option => option.Name == key);
        row.Actions = toggle;

        bool syncing = false;
        void Render()
        {
            syncing = true;
            toggle.IsOn = string.Equals(draft?.Effective(key).Scalar, "True", StringComparison.OrdinalIgnoreCase);
            syncing = false;
            bool pending = draft?.PendingPaths.Contains(key, StringComparer.Ordinal) == true;
            row.SetAttention(pending ? "未保存" : string.Empty, " · 点“保存”后生效");
            AutomationProperties.SetHelpText(toggle, pending ? "未保存。点“保存”后生效" : description);
        }

        toggle.Toggled += (_, _) =>
        {
            if (syncing)
                return;
            workspace.TrySet(target, key, SettingsValue.Text(toggle.IsOn ? "True" : "False"));
            Render();
        };
        Render();
        return row;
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
