using System;
using System.Collections.Generic;
using System.Linq;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Fusion.Settings.App.Views;

/// <summary>Shared layout for settings pages and groups.</summary>
public static class PageChrome
{
    /// <summary>A page with a title, a one-line purpose, and a scrollable body.</summary>
    public static ScrollViewer Create(string title, string subtitle, out StackPanel body, double maximumWidth = 880)
    {
        var column = new StackPanel
        {
            Spacing = 16,
            MaxWidth = maximumWidth,
            HorizontalAlignment = HorizontalAlignment.Left,
        };

        column.Children.Add(new TextBlock
        {
            Text = title,
            Style = (Style)Application.Current.Resources["TitleTextBlockStyle"],
        });

        column.Children.Add(new TextBlock
        {
            Text = subtitle,
            Opacity = 0.75,
            TextWrapping = TextWrapping.Wrap,
            Style = (Style)Application.Current.Resources["BodyTextBlockStyle"],
        });

        body = new StackPanel { Spacing = 24 };
        column.Children.Add(body);

        var viewport = new Grid();
        viewport.Children.Add(column);
        viewport.SizeChanged += (_, args) => column.Width = Math.Min(args.NewSize.Width, maximumWidth);
        return new ScrollViewer
        {
            Content = viewport,
            HorizontalContentAlignment = HorizontalAlignment.Stretch,
            Padding = new Thickness(32, 24, 32, 32),
            HorizontalScrollMode = ScrollMode.Disabled,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
        };
    }

    /// <summary>One titled group of rows. One card per group, not per row.</summary>
    public static void AddSection(StackPanel body, string title, string? note,
                                  IEnumerable<FrameworkElement> rows)
    {
        var rowList = rows.ToList();
        if (rowList.Count == 0)
        {
            return;
        }

        var header = new StackPanel { Spacing = 2 };
        header.Children.Add(new TextBlock
        {
            Text = title,
            Style = (Style)Application.Current.Resources["SubtitleTextBlockStyle"],
        });

        if (!string.IsNullOrEmpty(note))
        {
            header.Children.Add(new TextBlock
            {
                Text = note,
                Opacity = 0.7,
                TextWrapping = TextWrapping.Wrap,
                Style = (Style)Application.Current.Resources["CaptionTextBlockStyle"],
            });
        }

        var section = new StackPanel { Spacing = 8 };
        section.Children.Add(header);
        foreach (var row in rowList)
            section.Children.Add(row);
        body.Children.Add(section);
    }

    /// <summary>A short inline note, used for limitations that must stay visible.</summary>
    public static TextBlock Note(string text) => new()
    {
        Text = text,
        Opacity = 0.75,
        TextWrapping = TextWrapping.Wrap,
        Style = (Style)Application.Current.Resources["CaptionTextBlockStyle"],
    };
}
