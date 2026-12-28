using System;
using System.Collections.Generic;

namespace Fusion.Settings.Presentation;

// The final width may have been rounded down. Arrange the measured slots verbatim.
internal sealed class WrapLayout(double limit, double horizontalSpacing, double verticalSpacing)
{
    private readonly List<(double X, double Y, double Width, double Height)> slots = new();
    private double x;
    private double y;
    private double rowHeight;

    public double Width { get; private set; }
    public double Height => y + rowHeight;
    public (double X, double Y, double Width, double Height) this[int index] => slots[index];

    public void Add(double width, double height)
    {
        if (x > 0 && x + width > limit)
        {
            x = 0;
            y += rowHeight + verticalSpacing;
            rowHeight = 0;
        }
        slots.Add((x, y, width, height));
        Width = Math.Min(limit, Math.Max(Width, x + width));
        x += width + horizontalSpacing;
        rowHeight = Math.Max(rowHeight, height);
    }
}
