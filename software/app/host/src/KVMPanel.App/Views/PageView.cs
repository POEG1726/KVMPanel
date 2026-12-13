// Adapted from Fantec (MIT License, Copyright (c) 2026 Fantec contributors).

using KVMPanel.App.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace KVMPanel.App.Views;

/// <summary>A scrolling page of white section cards, as Fantec's settings page.</summary>
public abstract partial class PageView : UserControl
{
    protected PageView(Session session, double maxWidth = 760)
    {
        Session = session;
        Stack = new StackPanel { Spacing = 12, MaxWidth = maxWidth, HorizontalAlignment = HorizontalAlignment.Left, Padding = new(18, 14, 18, 24) };
        Scroller = Wheel.Scroll(new ScrollView { Content = Stack, Background = Look.Clear });
        Content = Scroller;
        Notice = new InfoBar { Severity = InfoBarSeverity.Error, IsClosable = true, Visibility = Visibility.Collapsed };
        // A closed InfoBar still takes its margin, so it is collapsed while closed.
        Notice.RegisterPropertyChangedCallback(InfoBar.IsOpenProperty, (s, _) => ((InfoBar)s).Visibility = Visible(((InfoBar)s).IsOpen));
        Stack.Children.Add(Notice);
    }

    /// <summary>The page's own error line at its top.</summary>
    protected InfoBar Notice { get; }

    protected void ShowError(string message)
    {
        Notice.Severity = InfoBarSeverity.Error;
        Notice.Message = message;
        Notice.IsOpen = true;
    }

    protected void ClearError() => Notice.IsOpen = false;

    /// <summary>A combo box in the app's look; items are plain strings.</summary>
    protected static ComboBox Combo(IEnumerable<string> items, double width = 220)
    {
        var combo = new Controls.ArrowComboBox { Width = width, FontSize = 13 };
        combo.Loaded += Look.HidePill;
        foreach (var item in items) combo.Items.Add(item);
        return combo;
    }

    /// <summary>A label + control row, as Fantec's settings rows.</summary>
    protected static Grid Row(string label, FrameworkElement control, string? help = null) => Controls.FormRow.Labeled(label, control, help);

    protected static ToggleSwitch Toggle() => new() { OnContent = "", OffContent = "", MinWidth = 0 };

    protected Session Session { get; }
    public StackPanel Stack { get; }
    public ScrollView Scroller { get; }

    /// <summary>The page became visible.</summary>
    public virtual void Shown() { }

    /// <summary>The page was left.</summary>
    public virtual void Hidden() { }

    protected static Style Res(string key) => (Style)Application.Current.Resources[key];
    protected static Brush Brush(string key) => Look.Get(key);

    /// <summary>A titled card; its body is returned for rows.</summary>
    protected static (Border Card, StackPanel Body) Card(string title, string? glyph = null, double minWidth = 640)
    {
        var body = new StackPanel { Spacing = 6 };
        var heading = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8, Margin = new(0, 0, 0, 4) };
        if (glyph is not null) heading.Children.Add(new FontIcon { Glyph = glyph, FontSize = 16, Foreground = Look.Get("FSub") });
        heading.Children.Add(new TextBlock { Text = title, Style = Res("TitleText") });
        body.Children.Add(heading);
        var card = new Border { Style = Res("CardStyle"), Padding = new(16, 12, 16, 14), Child = body, MinWidth = minWidth };   // a page's cards line up whatever their content
        return (card, body);
    }

    /// <summary>A titled card added to the page.</summary>
    protected StackPanel Section(string title, string? glyph = null)
    {
        var (card, body) = Card(title, glyph);
        Stack.Children.Add(card);
        return body;
    }

    protected static TextBlock Line(string text = "", string style = "BodyText") =>
        new() { Text = text, Style = Res(style), TextWrapping = TextWrapping.Wrap, TextTrimming = TextTrimming.None };

    protected static Button Action(string text, Func<Task> run, bool accent = false)
    {
        var button = new Button { Content = text, Style = Res(accent ? "SmallAccentButton" : "SmallButton"), MinWidth = 88 };
        button.Click += async (_, _) => await run();
        return button;
    }

    protected static StackPanel Buttons(params UIElement[] buttons)
    {
        var row = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8, Margin = new(0, 6, 0, 0) };
        foreach (var b in buttons) row.Children.Add(b);
        return row;
    }

    protected static Visibility Visible(bool shown) => shown ? Visibility.Visible : Visibility.Collapsed;
}
