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
    private sealed record BoundKeys(ShortcutPresetBinding Preset, WorkspaceOption Option);

    internal static void AddTo(StackPanel body, SettingsWorkspace workspace, string group)
    {
        var rows = new List<SettingsRow>();
        foreach (var preset in PresentationMap.ShortcutPresets.Where(preset => preset.Group == group))
        {
            var bindings = new List<BoundKeys>();
            foreach (var entry in preset.Bindings)
            {
                if (WorkspaceOption.Bind(workspace, entry.Option) is { Description.IsKeyList: true } option)
                    bindings.Add(new(entry, option));
            }
            if (bindings.Count == preset.Bindings.Count)
                rows.Add(Create(workspace, preset, bindings));
        }

        PageChrome.AddSection(body, group, group == PresentationMap.KeysPaging ? "勾选即把这一对加入翻页键。" : null, rows);
    }

    private static SettingsRow Create(SettingsWorkspace workspace, ShortcutPreset preset,
        List<BoundKeys> bindings)
    {
        var box = new CheckBox { MinWidth = 0 };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(box, preset.Name);
        var row = new SettingsRow
        {
            Header = preset.Name,
            Actions = box,
            Description = preset.Description ?? string.Empty,
        };

        bool syncing = false;
        void Render()
        {
            if (syncing)
                return;

            syncing = true;
            box.IsChecked = bindings.All(binding => binding.Preset.IsChecked(KeyBindingList.FromValue(binding.Option.Value)));
            syncing = false;
            row.SetAttention(bindings.Any(binding => binding.Option.HasChanges) ? "未保存" : string.Empty, " · 点“保存”后生效");
        }

        void Change(bool enabled)
        {
            if (syncing)
                return;

            // Draft notifications from an individual list cannot re-enter the checkbox
            // while a preset is still updating its other lists.
            syncing = true;
            try
            {
                foreach (var binding in bindings)
                {
                    var keys = KeyBindingList.FromValue(binding.Option.Value);
                    if (binding.Preset.Apply(keys, enabled))
                        binding.Option.TrySet(keys.ToValue());
                }
            }
            finally
            {
                syncing = false;
                Render();
            }
        }

        box.Checked += (_, _) => Change(true);
        box.Unchecked += (_, _) => Change(false);
        BoundOptionRow.Follow(row, workspace, Render);
        return row;
    }
}
