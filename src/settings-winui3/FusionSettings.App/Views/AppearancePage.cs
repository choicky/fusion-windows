using System;
using System.Globalization;
using System.Collections.Generic;
using Fusion.Settings.App.Controls;
using Fusion.Settings.Model;
using Fusion.Settings.Presentation;
using Fusion.Settings.Workspace;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace Fusion.Settings.App.Views;

public sealed class AppearancePage : SettingsPageBase
{
    private const string Entry = PresentationMap.PageAppearance;
    // Mirrors fusion::tsf::kIndexScalePercent in src/tsf/candidate_layout.hpp; a native test
    // fails if the two values differ.
    private const int IndexScalePercent = 80;
    private static readonly string[] Samples =
        ["你好", "拟好", "你", "尼", "泥", "拟", "妮", "倪", "呢", "逆"];

    protected override UIElement BuildContent()
    {
        var page = PageChrome.Create("外观", "候选长什么样", out var body);
        body.Children.Add(Preview());
        AddGroup(body, Entry, PresentationMap.AppearanceWindow);

        var text = new List<FrameworkElement>();
        var font = WorkspaceOption.Bind(Workspace, new(OptionDomain.Presentation, "FontFamily"));
        var size = WorkspaceOption.Bind(Workspace, new(OptionDomain.Presentation, "FontSize"));
        foreach (var row in Placements(Entry, PresentationMap.AppearanceText))
        {
            if (row.Key.Name == "FontFamily" && font is not null)
                text.Add(BoundOptionRow.Create(Workspace, row, font, OptionRows.CreateFontEditor));
            else if (row.Key.Name == "FontSize" && size is not null)
                text.Add(BoundOptionRow.Create(Workspace, row, size,
                    (value, apply) => FontSlider(size.Description, value, apply)));
        }

        if (font is not null && size is not null)
        {
            var reset = new Button { Content = "恢复默认字体" };
            reset.Click += (_, _) =>
            {
                font.TrySet(font.Description.DefaultValue);
                size.TrySet(size.Description.DefaultValue);
            };
            text.Add(new SettingsRow { Header = "恢复默认字体", Actions = reset });
        }

        PageChrome.AddSection(body, PresentationMap.AppearanceText, null, text);
        AddAdvanced(body, Entry);
        return page;
    }

    private SettingsRow Preview()
    {
        var layout = WorkspaceOption.Bind(Workspace, new(OptionDomain.Presentation, "CandidateLayout"));
        var family = WorkspaceOption.Bind(Workspace, new(OptionDomain.Presentation, "FontFamily"));
        var size = WorkspaceOption.Bind(Workspace, new(OptionDomain.Presentation, "FontSize"));
        var pageSize = WorkspaceOption.Bind(Workspace, new(OptionDomain.Pinyin, "PageSize"));
        var scroller = new ScrollViewer
        {
            HorizontalScrollMode = ScrollMode.Auto,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Auto,
            VerticalScrollMode = ScrollMode.Disabled,
        };
        var row = new SettingsRow
        {
            Header = PresentationMap.CandidatePreviewLabel,
            Description = PresentationMap.CandidatePreviewDescription,
            Details = scroller,
        };

        (string Layout, string Font, int Points, int Count)? previous = null;
        bool expanded = false;
        void Render()
        {
            var snapshot = (
                Layout: layout?.Value.Scalar ?? "Vertical",
                Font: family?.Value.Scalar ?? string.Empty,
                Points: ReadNumber(size?.Value, size?.Description.DefaultValue),
                Count: Math.Clamp(ReadNumber(pageSize?.Value, pageSize?.Description.DefaultValue), 1, Samples.Length));
            if (snapshot == previous)
                return;

            expanded = previous?.Layout == snapshot.Layout && expanded;
            previous = snapshot;
            Draw(snapshot);
        }

        // Candidate-window approximation, not the specification. The Settings client
        // previews values from the Host schema without referencing the TIP renderer.
        void Draw((string Layout, string Font, int Points, int Count) snapshot)
        {
            var sample = new StackPanel { Spacing = 6 };
            sample.Children.Add(new TextBlock { Text = PresentationMap.CandidatePreviewInput });
            sample.Children.Add(Candidates(snapshot, 0));
            if (snapshot.Layout == "AutoScroll")
            {
                if (expanded)
                    sample.Children.Add(Candidates(snapshot, Math.Min(snapshot.Count, Samples.Length - 1)));

                var toggle = new Button
                {
                    Content = expanded ? PresentationMap.CandidatePreviewCollapse : PresentationMap.CandidatePreviewExpand,
                };
                toggle.Click += (_, _) =>
                {
                    expanded = !expanded;
                    Draw(snapshot);
                };
                sample.Children.Add(toggle);
            }

            scroller.Content = new Border
            {
                HorizontalAlignment = HorizontalAlignment.Left,
                Padding = new Thickness(8),
                CornerRadius = new CornerRadius(6),
                BorderThickness = new Thickness(1),
                BorderBrush = (Brush)Application.Current.Resources["CardStrokeColorDefaultBrush"],
                Background = (Brush)Application.Current.Resources["CardBackgroundFillColorDefaultBrush"],
                Child = sample,
            };
        }

        BoundOptionRow.Follow(row, Workspace, Render);
        return row;
    }

    private static StackPanel Candidates((string Layout, string Font, int Points, int Count) snapshot, int offset)
    {
        var panel = new StackPanel
        {
            Orientation = snapshot.Layout == "Vertical" ? Orientation.Vertical : Orientation.Horizontal,
            Spacing = 3,
        };
        var bodySize = Math.Clamp(snapshot.Points * 96.0 / 72.0, 6.0, 96.0);
        // The active engine row carries the smaller dotless indices; the expanded sample
        // row is unnumbered, just as the candidate projection numbers only one row.
        bool numbered = offset == 0;
        for (var index = 0; index < snapshot.Count; index++)
        {
            bool selected = numbered && index == 0;
            var text = new TextBlock
            {
                Text = Samples[(offset + index) % Samples.Length],
                FontSize = bodySize,
                VerticalAlignment = VerticalAlignment.Center,
            };
            if (!string.IsNullOrWhiteSpace(snapshot.Font))
                text.FontFamily = new FontFamily(snapshot.Font);
            text.Foreground = (Brush)Application.Current.Resources[selected
                ? "TextOnAccentFillColorPrimaryBrush"
                : "TextFillColorPrimaryBrush"];

            FrameworkElement content = text;
            if (numbered)
            {
                var withIndex = new StackPanel
                {
                    Orientation = Orientation.Horizontal,
                    Spacing = Math.Max(2, bodySize * 0.25),
                    VerticalAlignment = VerticalAlignment.Center,
                };
                withIndex.Children.Add(new TextBlock
                {
                    Text = (index + 1).ToString(CultureInfo.InvariantCulture),
                    FontSize = Math.Max(6.0, bodySize * IndexScalePercent / 100.0),
                    VerticalAlignment = VerticalAlignment.Center,
                    Foreground = (Brush)Application.Current.Resources[selected
                        ? "TextOnAccentFillColorPrimaryBrush"
                        : "TextFillColorSecondaryBrush"],
                    FontFamily = text.FontFamily,
                });
                withIndex.Children.Add(text);
                content = withIndex;
            }

            panel.Children.Add(new Border
            {
                Padding = new Thickness(8, 3, 8, 3),
                CornerRadius = new CornerRadius(4),
                Background = selected ? (Brush)Application.Current.Resources["AccentFillColorDefaultBrush"] : null,
                Child = content,
            });
        }

        return panel;
    }

    private static FrameworkElement FontSlider(OptionDescription option, SettingsValue current,
        Func<SettingsValue, bool> apply)
    {
        var minimum = option.IntMinimum ?? 6;
        var maximum = option.IntMaximum ?? 48;
        var defaultSize = ReadNumber(option.DefaultValue, null);
        var slider = new Slider
        {
            Minimum = minimum,
            Maximum = maximum,
            StepFrequency = 1,
            Value = Math.Clamp(ReadNumber(current, option.DefaultValue), minimum, maximum),
            MinWidth = 230,
        };

        var ticks = new Grid();
        for (var i = 0; i < 3; i++)
            ticks.ColumnDefinitions.Add(new ColumnDefinition());
        AddMark($"最小 {minimum}", 0, HorizontalAlignment.Left);
        AddMark($"默认 {defaultSize}", 1, HorizontalAlignment.Center);
        AddMark($"最大 {maximum}", 2, HorizontalAlignment.Right);

        var markers = new Grid { Margin = new Thickness(7, 0, 7, 0) };
        markers.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(defaultSize - minimum, GridUnitType.Star) });
        markers.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(maximum - defaultSize, GridUnitType.Star) });
        AddMarker(0, HorizontalAlignment.Left, "TextFillColorSecondaryBrush");
        AddMarker(1, HorizontalAlignment.Left, "AccentFillColorDefaultBrush");
        AddMarker(1, HorizontalAlignment.Right, "TextFillColorSecondaryBrush");

        var currentLabel = new TextBlock();
        void UpdateLabel() => currentLabel.Text = $"{slider.Value:0} 磅";
        UpdateLabel();
        slider.ValueChanged += (_, args) =>
        {
            if (!apply(SettingsValue.Text(((int)args.NewValue).ToString(CultureInfo.InvariantCulture))))
                slider.Value = args.OldValue;
            UpdateLabel();
        };

        var panel = new StackPanel { Spacing = 2 };
        panel.Children.Add(currentLabel);
        panel.Children.Add(slider);
        panel.Children.Add(markers);
        panel.Children.Add(ticks);
        return panel;

        void AddMarker(int column, HorizontalAlignment alignment, string brush)
        {
            var marker = new Border
            {
                Height = 5, Width = 2,
                HorizontalAlignment = alignment,
                Background = (Brush)Application.Current.Resources[brush],
            };
            Grid.SetColumn(marker, column);
            markers.Children.Add(marker);
        }

        void AddMark(string label, int column, HorizontalAlignment alignment)
        {
            var mark = PageChrome.Note(label);
            mark.HorizontalAlignment = alignment;
            Grid.SetColumn(mark, column);
            ticks.Children.Add(mark);
        }
    }

    private static int ReadNumber(SettingsValue? value, SettingsValue? fallback) =>
        int.TryParse(value?.Scalar, CultureInfo.InvariantCulture, out var number) ? number :
        int.TryParse(fallback?.Scalar, CultureInfo.InvariantCulture, out var defaultValue) ? defaultValue : 11;
}
