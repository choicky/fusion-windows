using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Automation.Peers;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Controls;

/// <summary>A full-width themed card with a reading area, actions, and optional details.</summary>
/// <remarks>
/// A row takes no tab stop. Tab reaches the caller's actions, detail controls and native
/// expander in visual order. Space or Enter on the expander header toggles expansion.
/// The header and description give the row its automation name and help text. Callers
/// supply names for interactive elements and use a decorative, non-focusable leading icon.
/// Row properties are set in code on the UI thread.
/// </remarks>
public sealed partial class SettingsRow : UserControl
{
    public SettingsRow() => InitializeComponent();

    public string Header
    {
        get => TitleText.Text;
        set
        {
            TitleText.Text = value;
            AutomationProperties.SetName(this, value);
        }
    }

    public string Description
    {
        get => DescriptionText.Text;
        set
        {
            DescriptionText.Text = value;
            DescriptionText.Visibility = Shown(value.Length != 0);
            AutomationProperties.SetHelpText(this, value);
        }
    }

    public string Secondary
    {
        get => SecondaryText.Text;
        set
        {
            SecondaryText.Text = value;
            SecondaryText.Visibility = Shown(value.Length != 0);
        }
    }

    /// <summary>Shows a theme-aware attention label and optional explanatory text.</summary>
    public void SetAttention(string label, string detail = "")
    {
        AttentionLabel.Text = label;
        AttentionDetail.Text = detail;
        AttentionText.Visibility = Shown(label.Length != 0);
    }

    public string Caution
    {
        get => CautionText.Text;
        set
        {
            CautionText.Text = value;
            CautionText.Visibility = Shown(value.Length != 0);
        }
    }

    public FrameworkElement? LeadingControl
    {
        get => IconHost.Content as FrameworkElement;
        set
        {
            IconHost.Content = value;
            IconHost.Visibility = Shown(value is not null);
        }
    }

    public IconElement? LeadingIcon
    {
        get => IconHost.Content as IconElement;
        set
        {
            IconHost.Content = value;
            IconHost.Visibility = Shown(value is not null);
        }
    }

    public FrameworkElement? Actions
    {
        get => ActionHost.Content as FrameworkElement;
        set => ActionHost.Content = value;
    }

    public FrameworkElement? Details
    {
        get => DetailHost.Content as FrameworkElement;
        set
        {
            DetailHost.Content = value;
            DetailHost.Visibility = Shown(value is not null);
        }
    }

    public void SetExpandableContent(string label, FrameworkElement? content, bool initiallyExpanded = false)
    {
        ExpanderHost.Header = label;
        ExpanderHost.IsExpanded = initiallyExpanded;
        AutomationProperties.SetName(ExpanderHost, label);
        ExpanderHost.Content = content;
        ExpanderHost.Visibility = Shown(content is not null);
        bool standalone = content is not null && Header.Length == 0 && Description.Length == 0 &&
            Actions is null && Details is null && LeadingControl is null;
        HeaderGrid.Visibility = Shown(!standalone);
        Card.Style = standalone ? null : (Style)Resources["RowCard"];
        if (Header.Length == 0 && content is not null)
            AutomationProperties.SetName(this, label);
    }

    protected override AutomationPeer OnCreateAutomationPeer() => new RowPeer(this);

    private sealed class RowPeer(SettingsRow owner) : FrameworkElementAutomationPeer(owner)
    {
        protected override AutomationControlType GetAutomationControlTypeCore() => AutomationControlType.Group;
    }

    private static Visibility Shown(bool show) => show ? Visibility.Visible : Visibility.Collapsed;
}
