using System;
using System.ComponentModel;
using System.Linq;
using Fusion.Settings.Model;
using Fusion.Settings.Presentation;
using Fusion.Settings.Workspace;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Controls;

internal static class BoundOptionRow
{
    internal static SettingsRow Create(SettingsWorkspace workspace, PresentedRow item,
        WorkspaceOption binding, Func<SettingsValue, Func<SettingsValue, bool>, FrameworkElement>? createEditor = null,
        SettingsRow? targetRow = null, Action<bool>? renderPending = null)
    {
        var placement = item.Placement;
        var option = binding.Description;
        var name = placement.Label ?? option.Description;
        var help = placement.Help ?? string.Empty;
        var label = string.IsNullOrWhiteSpace(name) ? option.Name : name;
        var row = targetRow ?? new SettingsRow { Header = label };
        var editor = new ContentControl();
        var dependency = item.Dependency is { } rule
            ? WorkspaceOption.Bind(workspace, rule.Controller)
            : null;

        Func<KeyChord, string?>? overlap = null;
        if (item.Key.Domain == OptionDomain.Pinyin && option.IsKeyList)
        {
            var peers = WorkspaceOption.Keys(workspace)
                .Where(key => key.Domain == item.Key.Domain && key != item.Key)
                .Select(key => (Key: key, Binding: WorkspaceOption.Bind(workspace, key)))
                .Where(candidate => candidate.Binding?.Description.IsKeyList == true)
                .ToArray();
            overlap = chord =>
            {
                foreach (var peer in peers)
                {
                    if (KeyBindingList.FromValue(peer.Binding!.Value).Contains(chord))
                    {
                        var peerName = PresentationMap.Find(peer.Key)?.Primary.Label ?? peer.Binding.Description.Description;
                        return $"与「{peerName}」使用了同一个按键。";
                    }
                }
                return null;
            };
        }

        SettingsValue? displayed = null;
        void Render()
        {
            var value = binding.Value;
            if (!value.Equals(displayed))
            {
                displayed = value;
                var control = createEditor is null
                    ? OptionRows.CreateControl(option, value, Apply, overlap, placement.EnumLabels)
                    : createEditor(value, Apply);
                AutomationProperties.SetName(control, label);
                editor.Content = control;
            }

            var disabled = dependency is not null && item.Dependency is { } condition &&
                string.Equals(dependency.Value.Scalar, condition.DisabledValue, StringComparison.OrdinalIgnoreCase);
            editor.IsEnabled = !disabled;
            row.Description = disabled ? (help + " " + item.Dependency!.Reason).Trim() : help;
            row.Caution = PresentationMap.KeyDeliveryWarning(WindowsKeyDelivery.ForValue(option, value));
            if (renderPending is null)
                row.SetAttention(binding.HasChanges ? "未保存" : string.Empty, " · 点“保存”后生效");
            else
                renderPending(binding.HasChanges);
        }

        bool Apply(SettingsValue next)
        {
            var before = displayed;
            displayed = next;
            if (binding.TrySet(next))
            {
                Render();
                return true;
            }

            displayed = before;
            return false;
        }

        if (option.IsKeyList || option.Type == "List|String")
            row.Details = editor;
        else
            row.Actions = editor;

        Follow(row, workspace, Render);
        return row;
    }

    internal static void Follow(FrameworkElement row, SettingsWorkspace workspace, Action render)
    {
        void Changed(object? sender, PropertyChangedEventArgs args)
        {
            if (args.PropertyName == nameof(SettingsWorkspace.HasChanges))
                render();
        }

        row.Loaded += (_, _) =>
        {
            workspace.PropertyChanged += Changed;
            render();
        };
        row.Unloaded += (_, _) => workspace.PropertyChanged -= Changed;
        render();
    }
}
