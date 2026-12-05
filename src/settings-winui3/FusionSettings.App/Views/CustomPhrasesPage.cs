using System;
using System.ComponentModel;
using System.Globalization;
using System.Threading.Tasks;
using Fusion.Settings.App.Controls;
using Fusion.Settings.Model;
using Fusion.Settings.Presentation;
using Fusion.Settings.Workspace;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

public sealed class CustomPhrasesPage : SettingsPageBase
{
    public const string PageTag = "custom-phrases";

    public CustomPhrasesPage()
    {
        Loaded += async (_, _) =>
        {
            if (Workspace.CustomPhrases is null && Workspace.CustomPhraseNotice.Length == 0)
                await ReloadAsync();
        };
    }

    protected override UIElement BuildContent()
    {
        var page = PageChrome.Create(PresentationMap.PhraseCustom, PresentationMap.CustomPhraseHelp,
                                     out var body);
        var notice = new InfoBar { IsClosable = false };
        void UpdateNotice()
        {
            notice.Message = Workspace.CustomPhraseNotice;
            notice.IsOpen = notice.Message.Length != 0;
            notice.Severity = Workspace.CustomPhrases is { HasChanges: false } &&
                              notice.Message == PresentationMap.CustomPhraseSaved
                ? InfoBarSeverity.Success : InfoBarSeverity.Informational;
        }
        void OnChanged(object? sender, PropertyChangedEventArgs args)
        {
            if (args.PropertyName == nameof(SettingsWorkspace.CustomPhraseNotice))
                UpdateNotice();
        }

        notice.Loaded += (_, _) => Workspace.PropertyChanged += OnChanged;
        notice.Unloaded += (_, _) => Workspace.PropertyChanged -= OnChanged;
        UpdateNotice();
        body.Children.Add(notice);

        var tools = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        var reload = new Button { Content = PresentationMap.CustomPhraseReload };
        reload.Click += async (_, _) => await ReloadAsync();
        tools.Children.Add(reload);
        body.Children.Add(tools);
        if (Workspace.CustomPhrases is not { } draft)
            return page;

        var add = new Button { Content = PresentationMap.CustomPhraseAdd };
        add.Click += async (_, _) => await EditAsync(null, new CustomPhraseRow(string.Empty, 1, string.Empty, true));
        tools.Children.Insert(0, add);

        var rows = new StackPanel { Spacing = 8 };
        if (draft.Noncanonical)
            rows.Children.Add(PageChrome.Note(PresentationMap.CustomPhraseRewriteWarning));
        if (draft.Edits.Count == 0)
            rows.Children.Add(PageChrome.Note(PresentationMap.CustomPhraseEmpty));
        for (int i = 0; i < draft.Edits.Count; ++i)
            rows.Children.Add(CreateRow(draft, i));
        body.Children.Add(rows);
        return page;
    }

    private SettingsRow CreateRow(CustomPhraseDraft draft, int index)
    {
        var edit = draft.Edits[index];
        var value = edit.Value;
        var row = new SettingsRow
        {
            Header = value.Key,
            Description = value.Value,
        };

        void UpdateState(CustomPhraseEdit current)
        {
            row.Secondary = PresentationMap.CustomPhraseOrderLabel(current.Value.Order) +
                (current.Value.Enabled ? string.Empty : " · " + PresentationMap.CustomPhraseDisabled);
            row.SetAttention(current.IsChanged ? PresentationMap.CustomPhraseUnsaved : string.Empty);
        }

        var actions = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        var enabled = new CheckBox
        {
            Content = PresentationMap.CustomPhraseEnabled,
            IsChecked = value.Enabled,
            MinWidth = 0,
        };
        AutomationProperties.SetName(enabled, $"{value.Key} {PresentationMap.CustomPhraseEnabled}");
        enabled.Click += (_, _) =>
        {
            var current = draft.Edits[index].Value;
            if (Workspace.SetCustomPhrase(index, current with { Enabled = enabled.IsChecked == true }))
                UpdateState(draft.Edits[index]);
        };
        actions.Children.Add(enabled);

        var change = new Button { Content = PresentationMap.CustomPhraseEdit };
        AutomationProperties.SetName(change, $"{value.Key} {PresentationMap.CustomPhraseEdit}");
        change.Click += async (_, _) => await EditAsync(index, draft.Edits[index].Value);
        actions.Children.Add(change);

        var delete = new Button { Content = PresentationMap.CustomPhraseDelete };
        AutomationProperties.SetName(delete, $"{value.Key} {PresentationMap.CustomPhraseDelete}");
        delete.Click += (_, _) =>
        {
            if (Workspace.RemoveCustomPhrase(index))
                Refresh();
        };
        actions.Children.Add(delete);
        row.Actions = actions;
        UpdateState(edit);
        return row;
    }

    private async Task EditAsync(int? index, CustomPhraseRow entry)
    {
        var key = new TextBox { Header = PresentationMap.CustomPhraseKey, Text = entry.Key };
        var order = new TextBox
        {
            Header = PresentationMap.CustomPhraseOrder,
            Text = entry.Order.ToString(CultureInfo.InvariantCulture),
            InputScope = new Microsoft.UI.Xaml.Input.InputScope
            {
                Names = { new Microsoft.UI.Xaml.Input.InputScopeName(
                    Microsoft.UI.Xaml.Input.InputScopeNameValue.Number) },
            },
        };
        var value = new TextBox
        {
            Header = PresentationMap.CustomPhraseValue,
            Text = entry.Value,
            AcceptsReturn = true,
            TextWrapping = TextWrapping.Wrap,
            MinHeight = 100,
            MaxHeight = 260,
        };
        ScrollViewer.SetVerticalScrollBarVisibility(value, ScrollBarVisibility.Auto);
        var error = PageChrome.Note(string.Empty);
        var fields = new StackPanel { Spacing = 10 };
        fields.Children.Add(key);
        fields.Children.Add(order);
        fields.Children.Add(value);
        fields.Children.Add(error);

        bool valueEdited = false;
        var dialog = new ContentDialog
        {
            XamlRoot = XamlRoot,
            Title = index.HasValue ? PresentationMap.EditCustomPhrases : PresentationMap.CustomPhraseAdd,
            Content = fields,
            PrimaryButtonText = PresentationMap.CustomPhraseApply,
            CloseButtonText = PresentationMap.CustomPhraseCancel,
            DefaultButton = ContentDialogButton.Primary,
        };
        dialog.Opened += (_, _) => value.TextChanged += (_, _) => valueEdited = true;
        CustomPhraseRow? edited = null;
        dialog.PrimaryButtonClick += (_, args) =>
        {
            if (key.Text.Length == 0 || !AllAsciiLetters(key.Text) ||
                !int.TryParse(order.Text, NumberStyles.None, CultureInfo.InvariantCulture, out int rank) || rank < 1)
            {
                error.Text = PresentationMap.CustomPhraseInvalidRow;
                args.Cancel = true;
                return;
            }
            edited = entry with { Key = key.Text, Order = rank, Value = valueEdited ? value.Text : entry.Value };
        };

        if (await dialog.ShowAsync() == ContentDialogResult.Primary && edited is not null)
        {
            bool changed = index is int position ? Workspace.SetCustomPhrase(position, edited) :
                Workspace.AddCustomPhrase(edited);
            if (changed)
                Refresh();
        }
    }

    private static bool AllAsciiLetters(string key)
    {
        foreach (char ch in key)
        {
            if (ch is not (>= 'a' and <= 'z') and not (>= 'A' and <= 'Z'))
                return false;
        }
        return true;
    }

    private async Task ReloadAsync()
    {
        bool discard = Workspace.CustomPhrases?.HasChanges == true;
        if (discard)
        {
            var confirmation = new ContentDialog
            {
                XamlRoot = XamlRoot,
                Title = PresentationMap.CustomPhraseConfirmReload,
                PrimaryButtonText = PresentationMap.CustomPhraseDiscardAndReload,
                CloseButtonText = PresentationMap.CustomPhraseCancel,
                DefaultButton = ContentDialogButton.Close,
            };
            if (await confirmation.ShowAsync() != ContentDialogResult.Primary)
                return;
        }
        await Workspace.ReloadCustomPhrasesAsync(discardEdits: discard);
        Refresh();
    }
}
