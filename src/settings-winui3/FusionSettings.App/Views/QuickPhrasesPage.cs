using System;
using System.ComponentModel;
using System.Threading.Tasks;
using Fusion.Settings.App.Controls;
using Fusion.Settings.Model;
using Fusion.Settings.Presentation;
using Fusion.Settings.Workspace;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

public sealed class QuickPhrasesPage : SettingsPageBase
{
    public const string PageTag = "quick-phrases";

    private bool _syncingSets;

    public QuickPhrasesPage()
    {
        Loaded += async (_, _) =>
        {
            if (Workspace.QuickPhraseSets is null && Workspace.QuickPhraseNotice.Length == 0)
                await ReloadAsync();
        };
    }

    protected override UIElement BuildContent()
    {
        var page = PageChrome.Create(PresentationMap.EditQuickPhrases, PresentationMap.QuickPhraseHelp,
                                     out var body);
        var notice = new InfoBar { IsClosable = false };
        void UpdateNotice()
        {
            notice.Message = Workspace.QuickPhraseNotice;
            notice.IsOpen = notice.Message.Length != 0;
            notice.Severity = Workspace.QuickPhrases is { HasChanges: false } &&
                              notice.Message == PresentationMap.QuickPhraseSaved
                ? InfoBarSeverity.Success : InfoBarSeverity.Informational;
        }
        void OnChanged(object? sender, PropertyChangedEventArgs args)
        {
            if (args.PropertyName == nameof(SettingsWorkspace.QuickPhraseNotice))
                UpdateNotice();
        }

        notice.Loaded += (_, _) => Workspace.PropertyChanged += OnChanged;
        notice.Unloaded += (_, _) => Workspace.PropertyChanged -= OnChanged;
        UpdateNotice();
        body.Children.Add(notice);

        if (Workspace.QuickPhraseSets is { } sets)
            body.Children.Add(CreateSetPicker(sets));

        var tools = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        if (Workspace.QuickPhrases is not null)
        {
            var add = new Button { Content = PresentationMap.QuickPhraseAdd };
            add.Click += async (_, _) =>
                await EditAsync(null, new QuickPhraseEntry(string.Empty, string.Empty));
            tools.Children.Add(add);
        }
        var reload = new Button { Content = PresentationMap.QuickPhraseReload };
        reload.Click += async (_, _) => await ReloadAsync();
        tools.Children.Add(reload);
        body.Children.Add(tools);

        if (Workspace.QuickPhrases is not { } draft)
            return page;

        var rows = new StackPanel { Spacing = 8 };
        if (draft.SkippedLines > 0)
            rows.Children.Add(PageChrome.Note(PresentationMap.QuickPhraseSkippedNote(draft.SkippedLines)));
        else if (draft.Noncanonical)
            rows.Children.Add(PageChrome.Note(PresentationMap.QuickPhraseFormattingNote));

        if (draft.Edits.Count == 0)
            rows.Children.Add(PageChrome.Note(PresentationMap.QuickPhraseEmpty));
        for (int i = 0; i < draft.Edits.Count; ++i)
            rows.Children.Add(CreateRow(draft, i));
        body.Children.Add(rows);
        return page;
    }

    private FrameworkElement CreateSetPicker(QuickPhraseSetList sets)
    {
        var picker = new ComboBox { MinWidth = 320 };
        AutomationProperties.SetName(picker, PresentationMap.QuickPhraseSets);
        var names = new string[sets.Sets.Count];
        for (int i = 0; i < sets.Sets.Count; ++i)
        {
            names[i] = sets.Sets[i].Name;
            picker.Items.Add(SetLabel(sets.Sets[i]));
            if (sets.Sets[i].Name == Workspace.SelectedQuickPhraseSetName)
                picker.SelectedIndex = i;
        }

        picker.SelectionChanged += async (_, _) =>
        {
            if (_syncingSets || picker.SelectedIndex < 0 || picker.SelectedIndex >= names.Length)
                return;
            string name = names[picker.SelectedIndex];
            if (name == Workspace.SelectedQuickPhraseSetName)
                return;

            bool discard = Workspace.QuickPhrases?.HasChanges == true;
            if (discard && !await ConfirmAsync(PresentationMap.QuickPhraseConfirmSwitchSet,
                    PresentationMap.QuickPhraseDiscardAndReload))
            {
                _syncingSets = true;
                picker.SelectedIndex = System.Array.IndexOf(names, Workspace.SelectedQuickPhraseSetName);
                _syncingSets = false;
                return;
            }

            await Workspace.OpenQuickPhraseSetAsync(name, discardEdits: discard);
            Refresh();
        };

        var actions = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        var selected = Workspace.SelectedQuickPhraseSet;
        var toggle = new Button
        {
            Content = selected is { Enabled: true } ? PresentationMap.QuickPhraseDisable
                                                   : PresentationMap.QuickPhraseEnable,
            IsEnabled = selected is { Toggleable: true },
        };
        AutomationProperties.SetName(toggle, $"{PresentationMap.QuickPhraseSets} {toggle.Content}");
        toggle.Click += async (_, _) =>
        {
            if (Workspace.SelectedQuickPhraseSet is not { } current)
                return;
            await Workspace.SetQuickPhraseSetEnabledAsync(current.Name, !current.Enabled);
            Refresh();
        };
        actions.Children.Add(toggle);

        var restore = new Button
        {
            Content = PresentationMap.QuickPhraseRestore,
            IsEnabled = selected is { UserCopy: true },
        };
        restore.Click += async (_, _) =>
        {
            if (!await ConfirmAsync(PresentationMap.QuickPhraseRestore,
                    PresentationMap.QuickPhraseConfirmRestore))
                return;
            await Workspace.RestoreQuickPhraseSetAsync();
            Refresh();
        };
        actions.Children.Add(restore);

        var row = new SettingsRow
        {
            Header = PresentationMap.QuickPhraseSets,
            Description = selected is null ? string.Empty : SetLabel(selected),
            Actions = actions,
        };
        var panel = new StackPanel { Spacing = 8 };
        panel.Children.Add(row);
        panel.Children.Add(picker);
        return panel;
    }

    private static string SetLabel(QuickPhraseSet set)
    {
        string source = set.UserCopy ? PresentationMap.QuickPhraseUserCopy
                       : set.Installed ? PresentationMap.QuickPhraseInstalledCopy
                                       : PresentationMap.QuickPhraseNotCreated;
        string label = $"{set.Name}（{source} · {set.Entries} 条";
        return set.Enabled ? label + "）" : label + " · " + PresentationMap.QuickPhraseDisable + "）";
    }

    private SettingsRow CreateRow(QuickPhraseDraft draft, int index)
    {
        var edit = draft.Edits[index];
        var row = new SettingsRow
        {
            Header = edit.Value.Keyword,
            Description = edit.Value.Phrase,
        };

        void UpdateState(QuickPhraseEdit current)
        {
            row.Secondary = current.Value.Phrase.Length == 0
                ? PresentationMap.QuickPhraseBlankPhrase
                : string.Empty;
            row.SetAttention(current.IsChanged ? PresentationMap.CustomPhraseUnsaved : string.Empty);
        }

        var actions = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        var change = new Button { Content = PresentationMap.QuickPhraseEdit };
        AutomationProperties.SetName(change, $"{edit.Value.Keyword} {PresentationMap.QuickPhraseEdit}");
        change.Click += async (_, _) => await EditAsync(index, draft.Edits[index].Value);
        actions.Children.Add(change);

        var delete = new Button { Content = PresentationMap.QuickPhraseDelete };
        AutomationProperties.SetName(delete, $"{edit.Value.Keyword} {PresentationMap.QuickPhraseDelete}");
        delete.Click += (_, _) =>
        {
            if (Workspace.RemoveQuickPhrase(index))
                Refresh();
        };
        actions.Children.Add(delete);

        row.Actions = actions;
        UpdateState(edit);
        return row;
    }

    private async Task EditAsync(int? index, QuickPhraseEntry entry)
    {
        var keyword = new TextBox { Header = PresentationMap.QuickPhraseKeyword, Text = entry.Keyword };
        var value = new TextBox
        {
            Header = PresentationMap.QuickPhraseValue,
            AcceptsReturn = true,
            Text = entry.Phrase,
            TextWrapping = TextWrapping.Wrap,
            MinHeight = 100,
            MaxHeight = 260,
        };
        ScrollViewer.SetVerticalScrollBarVisibility(value, ScrollBarVisibility.Auto);
        var error = PageChrome.Note(string.Empty);
        var fields = new StackPanel { Spacing = 10 };
        fields.Children.Add(keyword);
        fields.Children.Add(value);
        fields.Children.Add(error);

        // An empty phrase read from the file may be edited or deleted, but never created.
        bool allowEmptyPhrase = index is int position &&
                                Workspace.QuickPhrases is { } draft &&
                                draft.Edits[position].Value.Phrase.Length == 0;
        var dialog = new ContentDialog
        {
            XamlRoot = XamlRoot,
            Title = index.HasValue ? PresentationMap.EditQuickPhrases : PresentationMap.QuickPhraseAdd,
            Content = fields,
            PrimaryButtonText = PresentationMap.QuickPhraseApply,
            CloseButtonText = PresentationMap.QuickPhraseCancel,
            DefaultButton = ContentDialogButton.Primary,
        };
        QuickPhraseEntry? edited = null;
        dialog.PrimaryButtonClick += (_, args) =>
        {
            if (!ValidKeyword(keyword.Text) || (value.Text.Length == 0 && !allowEmptyPhrase))
            {
                error.Text = PresentationMap.QuickPhraseInvalidEntry;
                args.Cancel = true;
                return;
            }
            edited = new QuickPhraseEntry(keyword.Text, value.Text);
        };

        if (await dialog.ShowAsync() == ContentDialogResult.Primary && edited is not null)
        {
            bool changed = index is int changedIndex ? Workspace.SetQuickPhrase(changedIndex, edited) :
                Workspace.AddQuickPhrase(edited);
            if (changed)
                Refresh();
        }
    }

    /// <summary>The writer's rule: a non-empty keyword with no Fcitx whitespace in it.</summary>
    private static bool ValidKeyword(string keyword)
    {
        if (keyword.Length == 0)
            return false;
        foreach (char ch in keyword)
        {
            if (ch is ' ' or '\t' or '\n' or '\r' or '\f' or '\v')
                return false;
        }
        return true;
    }

    private async Task ReloadAsync()
    {
        bool discard = Workspace.QuickPhrases?.HasChanges == true;
        if (discard && !await ConfirmAsync(PresentationMap.QuickPhraseConfirmReload,
                PresentationMap.QuickPhraseDiscardAndReload))
            return;
        await Workspace.ReloadQuickPhrasesAsync(discardEdits: discard);
        Refresh();
    }

    private async Task<bool> ConfirmAsync(string title, string primary)
    {
        var dialog = new ContentDialog
        {
            XamlRoot = XamlRoot,
            Title = title,
            PrimaryButtonText = primary,
            CloseButtonText = PresentationMap.QuickPhraseCancel,
            DefaultButton = ContentDialogButton.Close,
        };
        return await dialog.ShowAsync() == ContentDialogResult.Primary;
    }
}
