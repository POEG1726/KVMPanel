// Adapted from Fantec (MIT License, Copyright (c) 2026 Fantec contributors).

using KVMPanel.App.Services;
using KVMPanel.App.Views;
using Microsoft.UI.Input;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using Microsoft.UI.Xaml.Shapes;
using Windows.Graphics;

namespace KVMPanel.App;

public sealed partial class MainWindow : Window
{
    /// <summary>One entry of the left rail.</summary>
    internal sealed record Page(string Key, string Label, string Glyph, PageView View, Button Button, Rectangle Mark);

    private readonly Session _session;
    private readonly List<Page> _pages = [];
    private Page? _current;

    internal IReadOnlyList<Page> Pages => _pages;
    internal BoardView Board { get; }
    internal UpdateView Updates { get; }

    public MainWindow(IHostClient client, Options options)
    {
        InitializeComponent();
        Theming.ApplyControlLook(Root.Resources);
        ExtendsContentIntoTitleBar = true;
        SetTitleBar(TitleBar);
        Theming.Apply(Root, AppWindow);
        AppWindow.TitleBar.PreferredHeightOption = TitleBarHeightOption.Tall;
        var icon = System.IO.Path.Combine(AppContext.BaseDirectory, "Assets", "kvmpanel.ico");
        AppWindow.SetIcon(icon);
        TitleIcon.Source = new BitmapImage(new Uri(System.IO.Path.Combine(AppContext.BaseDirectory, "Assets", "kvmpanel-256.png")));
        var scale = Scale();
        AppWindow.Resize(new SizeInt32((int)(1100 * scale), (int)(780 * scale)));
        if (AppWindow.Presenter is OverlappedPresenter presenter)
        {
            presenter.PreferredMinimumWidth = (int)(860 * scale);
            presenter.PreferredMinimumHeight = (int)(560 * scale);
        }

        _session = new Session(client, DispatcherQueue, options.Demo);
        Board = new BoardView(_session);
        Add("overview", "Overview", "\uE80F", new OverviewView(_session));
        Add("capture", "Capture", "\uE9D9", new CaptureView(_session));
        Add("basalt", "Basalt", "\uE99A", new BasaltView(_session));
        Add("board", "KVMPanel", "\uE7F4", Board);
        Updates = new UpdateView(_session);
        Add("update", "Update", "\uE896", Updates);
        Add("bclk", "BCLK", "\uE945", new BclkPage(_session));
        Add("about", "About", "\uE946", new AboutView(_session));
        ShowBclk(false);

        _session.ConnectionChanged += OnConnection;
        _session.StatusChanged += () => ShowBclk(_session.Status?.Bclk.Compiled == true);
        _session.Failed += message => { ErrorBar.Message = message; ErrorBar.IsOpen = true; };
        foreach (var bar in new[] { ConnectionBar, ErrorBar })
        {
            // A closed InfoBar still takes its margin, so it is collapsed while closed.
            bar.Visibility = bar.IsOpen ? Visibility.Visible : Visibility.Collapsed;
            bar.RegisterPropertyChangedCallback(InfoBar.IsOpenProperty, (s, _) => ((InfoBar)s).Visibility = ((InfoBar)s).IsOpen ? Visibility.Visible : Visibility.Collapsed);
        }
        ConnectionBar.IsOpen = false;
        // The app is used with the mouse: Tab and the arrow keys never move focus. Typing in a box still works.
        FocusManager.GettingFocus += (_, e) =>
        {
            if (e.InputDevice == FocusInputDeviceKind.Keyboard && e.Direction != FocusNavigationDirection.None) e.TryCancel();
        };
        FocusManager.GotFocus += (_, e) =>
        {
            if (e.NewFocusedElement is TextBox box) Look.HideClearButton(box);     // no input box shows the clear button (X)
            if (e.NewFocusedElement is Control focused) focused.UseSystemFocusVisuals = false;
            if (e.NewFocusedElement is Control { FocusState: FocusState.Keyboard } control and not TextBox)
                DispatcherQueue.TryEnqueue(() => { if (control.FocusState == FocusState.Keyboard) control.Focus(FocusState.Programmatic); });
        };
        foreach (var page in _pages) Motion.Fade(page.View);
        Motion.Fade(ConnectionBar);
        Look.BlurOnOutsideClick(Root, () => _current?.Button);
        Root.Loaded += (_, _) =>
        {
            _session.Start();
            // Not connected after a moment: say so (the client has started the host by then).
            var timer = DispatcherQueue.CreateTimer();
            timer.Interval = TimeSpan.FromMilliseconds(1500);
            timer.IsRepeating = false;
            timer.Tick += (_, _) => OnConnection();
            timer.Start();
            if (options.Demo && options.Shots is { } folder) _ = Shots.RunAsync(this, folder);
        };
        Root.Loaded += (_, _) => Root.XamlRoot.Changed += (_, _) => UpdateTitleBar();   // click regions are in pixels, so redo them after a DPI change
        Dialogs.Shown += () => DispatcherQueue.TryEnqueue(UpdateTitleBar);
        Closed += async (_, _) => await client.DisposeAsync();
        StatusText.Text = options.Demo ? "Demo mode" : "";
        Select(_pages[0]);
    }

    private void Add(string key, string label, string glyph, PageView view)
    {
        var mark = new Rectangle
        {
            Width = 3, Height = 32, RadiusX = 1.5, RadiusY = 1.5, HorizontalAlignment = HorizontalAlignment.Left,
            Fill = Look.Get("FAccent"), Visibility = Visibility.Collapsed,
        };
        var content = new StackPanel { Spacing = 4, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center };
        content.Children.Add(new FontIcon { Glyph = glyph, FontSize = 20 });
        content.Children.Add(new TextBlock { Text = label, HorizontalAlignment = HorizontalAlignment.Center });
        var grid = new Grid();
        grid.Children.Add(mark);
        grid.Children.Add(content);
        var button = new Button { Style = (Style)Application.Current.Resources["RailButton"], Content = grid };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(button, label);
        var page = new Page(key, label, glyph, view, button, mark);
        button.Click += (_, _) => Select(page);
        view.Visibility = Visibility.Collapsed;
        Rail.Children.Add(button);
        PageHost.Children.Add(view);
        _pages.Add(page);
    }

    /// <summary>The BCLK page exists only while the host reports BCLK control compiled in.</summary>
    private void ShowBclk(bool shown)
    {
        var bclk = _pages.First(p => p.Key == "bclk");
        bclk.Button.Visibility = shown ? Visibility.Visible : Visibility.Collapsed;
        if (!shown && _current == bclk) Select(_pages[0]);
    }

    private void OnConnection()
    {
        ConnectionBar.IsOpen = !_session.Connected;
        StatusText.Text = (_session.Demo ? "Demo mode" : "") + (_session.Connected ? "" : (_session.Demo ? "  ·  " : "") + "Host not running");
        if (_session.Connected) _current?.View.Shown();       // read the page's data again
        else ShowBclk(false);
    }

    internal void Select(Page page)
    {
        if (_current is { } old && old != page) old.View.Hidden();
        _current = page;
        foreach (var p in _pages)
        {
            p.Button.Background = p == page ? Look.Get("FWash") : new SolidColorBrush(Microsoft.UI.Colors.Transparent);
            p.Mark.Visibility = p == page ? Visibility.Visible : Visibility.Collapsed;
            p.View.Visibility = p == page ? Visibility.Visible : Visibility.Collapsed;
        }
        if (_session.Connected) page.View.Shown();
        TitleBar.UpdateLayout();
        UpdateTitleBar();
    }

    public void BringToFront()
    {
        if (AppWindow.Presenter is OverlappedPresenter { State: OverlappedPresenterState.Minimized } presenter) presenter.Restore();
        AppWindow.Show();
        AppWindow.MoveInZOrderAtTop();
        Activate();
        SetForegroundWindow(WinRT.Interop.WindowNative.GetWindowHandle(this));
    }

    [System.Runtime.InteropServices.LibraryImport("user32.dll")]
    [return: System.Runtime.InteropServices.MarshalAs(System.Runtime.InteropServices.UnmanagedType.Bool)]
    private static partial bool SetForegroundWindow(nint window);

    private double Scale()
    {
        var hwnd = WinRT.Interop.WindowNative.GetWindowHandle(this);
        return Math.Max(1, Native.GetDpiForWindow(hwnd) / 96.0);
    }

    /// <summary>Resizes the window to a size in view pixels (for --shots).</summary>
    internal void ResizeTo(int width, int height)
    {
        var scale = Scale();
        AppWindow.Resize(new SizeInt32((int)(width * scale), (int)(height * scale)));
    }

    internal UIElement RootElement => Root;

    private void OnTitleBarSizeChanged(object sender, SizeChangedEventArgs e) => UpdateTitleBar();

    /// <summary>Places the gradient after the status text, and keeps the whole bar a drag area apart from the caption buttons.</summary>
    private void UpdateTitleBar()
    {
        var width = TitleBar.ActualWidth;
        if (width <= 0) return;
        Look.TopLimit = TitleBar.ActualHeight;
        var scale = TitleBar.XamlRoot?.RasterizationScale ?? Scale();
        CaptionColumn.Width = new GridLength(AppWindow.TitleBar.RightInset / scale);
        var a = BoundsOf(TitleContent, TitleBar).Right / width;
        StopA.Offset = Math.Clamp(a, 0, 1);
        StopB.Offset = Math.Clamp(Math.Max(a, 0.8), 0, 1);

        var r = BoundsOf(TitleBar, Root);
        var bar = new RectInt32((int)(r.X * scale), (int)(r.Y * scale), (int)(r.Width * scale), (int)(r.Height * scale));
        bar.Width = Math.Max(0, bar.Width - AppWindow.TitleBar.RightInset);     // leave the minimize, maximize and close buttons alone
        InputNonClientPointerSource.GetForWindowId(AppWindow.Id).SetRegionRects(NonClientRegionKind.Caption, [bar]);
    }

    private static Windows.Foundation.Rect BoundsOf(FrameworkElement element, UIElement relativeTo)
    {
        var origin = element.TransformToVisual(relativeTo).TransformPoint(new Windows.Foundation.Point(0, 0));
        return new Windows.Foundation.Rect(origin.X, origin.Y, element.ActualWidth, element.ActualHeight);
    }
}
