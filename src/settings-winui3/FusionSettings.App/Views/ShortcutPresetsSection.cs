using System;
using System.Collections.Generic;
using System.Linq;
using Fusion.Settings.App.Controls;
using Fusion.Settings.Model;
using Fusion.Settings.Presentation;
using Fusion.Settings.Workspace;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

internal static class ShortcutPresetsSection
{
    internal static void AddTo(StackPanel body, SettingsWorkspace workspace)
    {
        foreach (var group in PresentationMap.ShortcutPresets.GroupBy(preset => preset.Group))
        {
            var rows = new List<SettingsRow>();
            foreach (var preset in group)
            {
                var first = WorkspaceOption.Bind(workspace, preset.First);
                var second = WorkspaceOption.Bind(workspace, preset.Second);
                if (first is not null && second is not null)
                    rows.Add(Create(workspace, preset, first, second));
            }

            PageChrome.AddSection(body, group.Key, null, rows);
        }
    }

    private static SettingsRow Create(SettingsWorkspace workspace, ShortcutPreset preset,
        WorkspaceOption first, WorkspaceOption second)
    {
        var box = new CheckBox
        {
            MinWidth = 0,
        };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(box, preset.Name);
        var row = new SettingsRow { Header = preset.Name, Actions = box };
        if (preset.Group == PresentationMap.KeysPaging)
            row.Description = "勾选即把这一对加入翻页键。";

        bool syncing = false;
        void Render()
        {
            syncing = true;
            box.IsChecked = preset.Pair.IsChecked(KeyBindingList.FromValue(first.Value),
                KeyBindingList.FromValue(second.Value));
            syncing = false;
            row.SetAttention(first.HasChanges || second.HasChanges ? "未保存" : string.Empty, " · 点“保存”后生效");
        }

        void Change(bool enabled)
        {
            if (syncing)
                return;

            var firstKeys = KeyBindingList.FromValue(first.Value);
            var secondKeys = KeyBindingList.FromValue(second.Value);
            if (ShortcutPair.SetMembership(firstKeys, preset.Pair.First, enabled))
                first.TrySet(firstKeys.ToValue());
            if (ShortcutPair.SetMembership(secondKeys, preset.Pair.Second, enabled))
                second.TrySet(secondKeys.ToValue());

            Render();
        }

        box.Checked += (_, _) => Change(true);
        box.Unchecked += (_, _) => Change(false);
        BoundOptionRow.Follow(row, workspace, Render);
        return row;
    }
}
