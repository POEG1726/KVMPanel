// Adapted from Fantec (MIT License, Copyright (c) 2026 Fantec contributors).

using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Windows.Foundation;

namespace KVMPanel.App.Controls;

/// <summary>Wrapping grid of equal-width cards; each row is as tall as its tallest card and cards keep their own height.</summary>
public sealed partial class CardGrid : Panel
{
    public double MinItemWidth { get; set; } = 300;
    public double Spacing { get; set; } = 12;

    private int Columns(double width) =>
        double.IsInfinity(width) ? Math.Max(1, Visible().Count) : Math.Max(1, (int)((width + Spacing) / (MinItemWidth + Spacing)));

    private double ItemWidth(double width, int columns) =>
        double.IsInfinity(width) ? MinItemWidth : Math.Max(0, (width - Spacing * (columns - 1)) / columns);

    private List<UIElement> Visible() => Children.Where(c => c.Visibility == Visibility.Visible).ToList();

    protected override Size MeasureOverride(Size availableSize)
    {
        var columns = Columns(availableSize.Width);
        var itemWidth = ItemWidth(availableSize.Width, columns);
        var cards = Visible();
        foreach (var hidden in Children.Where(c => c.Visibility != Visibility.Visible)) hidden.Measure(new Size(0, 0));
        double height = 0, row = 0;
        for (var i = 0; i < cards.Count; i++)
        {
            var child = cards[i];
            child.Measure(new Size(itemWidth, double.PositiveInfinity));
            row = Math.Max(row, child.DesiredSize.Height);
            if (i % columns == columns - 1 || i == cards.Count - 1)
            {
                height += row + (height > 0 ? Spacing : 0);
                row = 0;
            }
        }
        var width = double.IsInfinity(availableSize.Width) ? columns * itemWidth + (columns - 1) * Spacing : availableSize.Width;
        return new Size(cards.Count == 0 ? 0 : width, height);
    }

    protected override Size ArrangeOverride(Size finalSize)
    {
        var columns = Columns(finalSize.Width);
        var itemWidth = ItemWidth(finalSize.Width, columns);
        var cards = Visible();
        double y = 0;
        for (var start = 0; start < cards.Count; start += columns)
        {
            var end = Math.Min(start + columns, cards.Count);
            double row = 0;
            for (var i = start; i < end; i++) row = Math.Max(row, cards[i].DesiredSize.Height);
            // Cards of one row share its height, so their frames line up.
            for (var i = start; i < end; i++)
                cards[i].Arrange(new Rect((i - start) * (itemWidth + Spacing), y, itemWidth, row));
            y += row + Spacing;
        }
        return finalSize;
    }
}
