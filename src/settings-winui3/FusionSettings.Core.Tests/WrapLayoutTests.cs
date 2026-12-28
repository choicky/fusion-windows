using Fusion.Settings.Presentation;

namespace Fusion.Settings.Tests;

internal static class WrapLayoutTests
{
    internal static void Run()
    {
        Harness.Section("fractional key editor layout");
        var layout = new WrapLayout(300, 6, 6);
        for (int i = 0; i < 3; ++i)
            layout.Add(95.9, 32);
        const double roundedWidth = 299.5;
        var last = layout[2];
        Harness.Check(last.X + last.Width > roundedWidth && layout.Width <= 300,
            "rounding alone would break the third key onto another line");
        Harness.Check(last.Y == 0 && last.Y + last.Height == layout.Height,
            "measured slots keep the last key above the following button");
        layout.Add(80, 40);
        Harness.Check(layout[3].X == 0 && layout[3].Y == 38 && layout.Height == 78,
            "an actual new line contributes its full height and spacing");
    }
}
