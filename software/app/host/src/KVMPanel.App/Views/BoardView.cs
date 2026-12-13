using System.Text.Json.Nodes;
using KVMPanel.App.Services;
using KVMPanel.Host.Contracts.Board;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;

namespace KVMPanel.App.Views;

/// <summary>
/// KVMPanel: the board's settings over board.call (the old "KVMPanel USB 设置" window, companion_ui.c). The board
/// trusts its USB host, so the page reads the settings as soon as it is shown; there is no login.
/// </summary>
public sealed partial class BoardView : PageView
{
    private enum Job { Get, Save, Apply, Verify }

    private const int ReconnectWaitMs = 1400 + 12000 + 2000;     // the old verify window plus the host's own polling

    // Settings
    private readonly StackPanel _settings = new() { Spacing = 12 };
    private readonly ComboBox _orientation = Combo(BoardChoices.OrientationLabels, 160);
    private readonly Slider _brightness = new() { Minimum = 0, Maximum = 100, StepFrequency = 1, Width = 200 };
    private readonly TextBlock _brightnessValue = Line("", "BodyText");
    private readonly NumberBox _sleep = new() { Width = 120, Minimum = 0, Maximum = 120, SmallChange = 1, ValidationMode = NumberBoxValidationMode.Disabled };
    private readonly ComboBox _language = Combo(BoardChoices.LanguageLabels, 160);
    private readonly ComboBox _chordTap = Combo(BoardChoices.ActionLabels, 180), _chordHold = Combo(BoardChoices.ActionLabels, 180);
    private readonly StackPanel _pageList = new() { Spacing = 2 };
    private readonly List<string> _pageOrder = [];
    private readonly HashSet<string> _pageShown = [];
    private readonly ComboBox _start = Combo(BoardChoices.PageLabels, 160);
    private readonly TextBox _thresholds = JsonBox(), _hidden = JsonBox();
    private readonly ToggleSwitch _remote = Toggle();
    private readonly CheckBox[] _usb = new CheckBox[BoardChoices.UsbOptions.Length];
    private readonly ComboBox _netMode = Combo(BoardChoices.NetModeLabels, 140);
    private readonly TextBlock _usbState = Line("", "BodyText");
    private readonly Button _applyButton, _saveButton, _refreshButton;
    private readonly ToggleSwitch _micDirectional = Toggle(), _micAuto = Toggle();
    private readonly Slider _micStrength = new() { Minimum = 0, Maximum = 100, StepFrequency = MicSettings.StrengthStep, SnapsTo = SliderSnapsTo.StepValues, Width = 200 };
    private readonly TextBlock _micValue = Line("", "BodyText");
    private readonly ComboBox _micLayout = Combo(BoardChoices.LayoutLabels, 220), _micPostfilter = Combo(BoardChoices.PostfilterLabels, 220);
    private readonly TextBlock _micRaw = Line("Board supports raw audio only", "SubText"), _micNoGtcrn = Line("Board firmware has no GTCRN", "SubText");
    // Status line under both states
    private readonly TextBlock _status = Line(BoardMessages.Intro, "BodyText");

    private JsonNode? _current;            // config last read from the board; null = not read yet
    private MicSettings _micBefore = MicSettings.Defaults;
    private MicReport _micReport;
    private bool _busy;
    private int _reconnectedBefore = -1;
    private CancellationTokenSource? _reconnectWait;

    public BoardView(Session session) : base(session)
    {
        // Status and session actions, always on top.
        var (statusCard, statusBody) = Card("KVMPanel board", "\uE7F4");
        statusBody.Children.Add(_status);
        _refreshButton = Action("Refresh", () => RunAsync(Job.Get, "config.get"));
        statusBody.Children.Add(Buttons(_refreshButton));
        Stack.Children.Add(statusCard);
        Stack.Children.Add(_settings);

        // Display
        var (display, displayBody) = Card("Display", "\uE7F8");
        displayBody.Children.Add(Row("Orientation", _orientation));
        _brightness.ValueChanged += (_, _) => _brightnessValue.Text = $"{_brightness.Value:0}%";
        var brightness = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 10 };
        _brightnessValue.Width = 44;
        brightness.Children.Add(_brightness);
        brightness.Children.Add(_brightnessValue);
        displayBody.Children.Add(Row("Brightness", brightness));
        _sleep.GotFocus += Look.HideClearButton;
        displayBody.Children.Add(Row("Sleep when PC is offline (min, 0 = off)", _sleep));
        displayBody.Children.Add(Row("Language", _language));
        _settings.Children.Add(display);

        // Case keys: the up + down chord shortcuts
        var (keys, keysBody) = Card("Case keys", "\uE765");
        keysBody.Children.Add(Row("Up + down", _chordTap));
        keysBody.Children.Add(Row("Up + down, hold 2 s", _chordHold));
        _settings.Children.Add(keys);

        // Pages
        var (pages, pagesBody) = Card("Pages", "\uE8A9");
        pagesBody.Children.Add(Line("Tick the pages to show and set their order. Home stays first and Settings last.", "SubText"));
        pagesBody.Children.Add(_pageList);
        pagesBody.Children.Add(Row("Start page", _start));
        _settings.Children.Add(pages);

        // Advanced
        var (advanced, advancedBody) = Card("Advanced", "\uE9E9");
        advancedBody.Children.Add(Line("Alert thresholds JSON (object; removed entries clear them on the board)", "BodyText"));
        advancedBody.Children.Add(_thresholds);
        advancedBody.Children.Add(Line("Hidden metrics JSON (array)", "BodyText"));
        advancedBody.Children.Add(_hidden);
        _settings.Children.Add(advanced);

        // Remote KVM
        var (remote, remoteBody) = Card("Remote KVM", "\uE703");
        remoteBody.Children.Add(Row("Enable remote KVM", _remote));
        _settings.Children.Add(remote);

        // USB functions
        var (usb, usbBody) = Card("USB functions", "\uECF0");
        var grid = new Grid { ColumnSpacing = 12, RowSpacing = 2 };
        for (var c = 0; c < 3; ++c) grid.ColumnDefinitions.Add(new() { Width = new(1, GridUnitType.Star) });
        for (var r = 0; r < 3; ++r) grid.RowDefinitions.Add(new() { Height = GridLength.Auto });
        for (var i = 0; i < _usb.Length; ++i)
        {
            var box = _usb[i] = new CheckBox { Content = BoardChoices.UsbOptions[i].Name, FontSize = 13, MinWidth = 0 };
            Grid.SetColumn(box, i % 3);
            Grid.SetRow(box, i / 3);
            grid.Children.Add(box);
        }
        usbBody.Children.Add(grid);
        usbBody.Children.Add(Row("Network mode", _netMode));
        _usbState.Foreground = Look.Get("FSub");
        usbBody.Children.Add(_usbState);
        _applyButton = Action("Apply USB", ApplyUsbAsync);
        usbBody.Children.Add(Buttons(_applyButton));
        _settings.Children.Add(usb);

        // Microphone array
        var (mic, micBody) = Card("Microphone array", "\uE720");
        micBody.Children.Add(_micRaw);
        _micDirectional.Toggled += (_, _) => EnableAudioControls();
        _micAuto.Toggled += (_, _) => EnableAudioControls();
        micBody.Children.Add(Row("Directional", _micDirectional));
        micBody.Children.Add(Row("Adaptive noise reduction", _micAuto));
        _micStrength.ValueChanged += (_, e) =>
        {
            var snapped = MicSettings.Snap((int)Math.Round(e.NewValue));
            if (snapped != e.NewValue) _micStrength.Value = snapped;
            ShowMicStrength();
        };
        var strength = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 10 };
        _micValue.Width = 56;
        strength.Children.Add(_micStrength);
        strength.Children.Add(_micValue);
        micBody.Children.Add(Row("Noise reduction strength", strength));
        micBody.Children.Add(Row("Microphone layout", _micLayout));
        micBody.Children.Add(Row("Post-filter", _micPostfilter));
        micBody.Children.Add(_micNoGtcrn);
        _settings.Children.Add(mic);

        // Save
        _saveButton = Action("Save settings", SaveAsync, accent: true);
        var (save, saveBody) = Card("Save", "\uE74E");
        saveBody.Children.Add(Line("Only changed fields are sent; changes made elsewhere are kept.", "SubText"));
        saveBody.Children.Add(Buttons(_saveButton));
        _settings.Children.Add(save);

        Update();
    }

    private static TextBox JsonBox()
    {
        var box = new TextBox { MaxLength = 4095, HorizontalAlignment = HorizontalAlignment.Stretch, FontFamily = new("Cascadia Mono, Consolas"), FontSize = 13 };
        box.GotFocus += (s, _) => Look.HideClearButton((TextBox)s);
        return box;
    }

    /// <summary>The settings come straight from the board over USB, so they are read whenever the page opens unread.</summary>
    public override void Shown()
    {
        if (_current is null && !_busy)
            _ = RunAsync(Job.Get, "config.get");
    }

    /// <summary>enable_controls: what can be pressed in the current state.</summary>
    private void Update()
    {
        var ready = _current is not null && !_busy;
        _settings.Visibility = Visible(_current is not null);
        _refreshButton.IsEnabled = !_busy;
        _saveButton.IsEnabled = _applyButton.IsEnabled = ready;
        EnableAudioControls();
    }

    private async Task SaveAsync()
    {
        if (_current is null || _busy) return;
        var (patch, error) = BoardPatch.Build(Form(), _current, _micBefore);
        if (patch is null)
        {
            _status.Text = error!;
            return;
        }
        await RunAsync(Job.Save, "config.patch", patch);
    }

    private async Task ApplyUsbAsync()
    {
        if (_current is null || _busy) return;
        _reconnectedBefore = Session.Status?.Board.Reconnected ?? 0;
        await RunAsync(Job.Apply, "usb.apply");
    }

    /// <summary>One board request; the reply is shown as companion_ui_receive did.</summary>
    private async Task RunAsync(Job job, string method, JsonObject? parameters = null)
    {
        _busy = true;
        Update();
        _status.Text = BoardMessages.Busy;
        BoardReply reply;
        try
        {
            reply = BoardReply.Parse(await Session.BoardAsync(method, parameters));
        }
        catch (HostException ex)
        {
            Receive(job, BoardReply.Failure(ex.Code), ex.Message);
            return;
        }
        Receive(job, reply, null);
    }

    private void Receive(Job job, BoardReply reply, string? hostMessage)
    {
        _busy = false;
        if (reply.Ok)
        {
            if (job == Job.Apply)
            {
                _busy = true;
                _usbState.Text = BoardMessages.Reenumerating;
                _ = WaitForReconnectAsync();
            }
            else
            {
                _status.Text = job == Job.Save ? BoardMessages.Saved : job == Job.Verify ? BoardMessages.Reconnected : BoardMessages.Read;
                ReadSettings(reply.Data);
            }
        }
        else
        {
            var (kind, message) = BoardMessages.ForError(reply.Error);
            if (kind == BoardErrorKind.Other && !string.IsNullOrEmpty(hostMessage)) message = hostMessage;
            _status.Text = message;
        }
        Update();
    }

    /// <summary>After usb.apply the host polls the board back and counts board.reconnected up once it answers.</summary>
    private async Task WaitForReconnectAsync()
    {
        _reconnectWait?.Cancel();
        var wait = _reconnectWait = new CancellationTokenSource(ReconnectWaitMs);
        try
        {
            while (Session.Status?.Board.Reconnected is not { } count || count <= _reconnectedBefore)
                await Task.Delay(200, wait.Token);
        }
        catch (OperationCanceledException)
        {
            if (wait != _reconnectWait) return;
            Receive(Job.Verify, BoardReply.Failure("usb_reconnect_timeout"), null);
            return;
        }
        if (wait != _reconnectWait) return;
        await RunAsync(Job.Verify, "config.get");
    }

    /// <summary>read_settings: refresh the form from the board, keeping requested USB separate from applied USB.</summary>
    private void ReadSettings(JsonNode? data)
    {
        var config = BoardJson.Item(data, "config");
        if (!BoardMessages.Complete(config))
        {
            _status.Text = BoardMessages.Incomplete;
            return;
        }
        _current = config!.DeepClone();
        var panel = BoardJson.Item(config, "panel");
        var usb = BoardJson.Item(config, "usb");
        var keys = BoardJson.Item(config, "keys");
        SetChoice(_orientation, BoardChoices.Orientations, BoardJson.String(BoardJson.Item(panel, "orientation")));
        SetChoice(_language, BoardChoices.Languages, BoardJson.String(BoardJson.Item(panel, "language")));
        SetChoice(_chordTap, BoardChoices.Actions, BoardJson.String(BoardJson.Item(keys, "chord_tap")));
        SetChoice(_chordHold, BoardChoices.Actions, BoardJson.String(BoardJson.Item(keys, "chord_hold")));
        SetChoice(_netMode, BoardChoices.NetModes, BoardJson.String(BoardJson.Item(usb, "net_mode")));
        SetChoice(_start, BoardChoices.Pages, BoardJson.String(BoardJson.Item(panel, "start_page")));
        _brightness.Value = Math.Clamp(BoardJson.Int(BoardJson.Item(panel, "brightness")), 0, 100);
        _brightnessValue.Text = $"{_brightness.Value:0}%";
        _sleep.Value = BoardJson.Int(BoardJson.Item(panel, "offline_sleep_min"));

        var shown = (BoardJson.Item(panel, "pages") as JsonArray)?.Select(BoardJson.String).OfType<string>()
            .Where(p => BoardChoices.IndexOf(BoardChoices.Pages, p) >= 0).Distinct().ToList() ?? [];
        if (shown.Count == 0) shown = [.. BoardChoices.Pages];
        _pageShown.Clear();
        foreach (var p in shown) _pageShown.Add(p);
        _pageShown.Add("home");
        _pageOrder.Clear();
        _pageOrder.Add("home");
        _pageOrder.AddRange(shown.Where(p => p != "home"));
        _pageOrder.AddRange(BoardChoices.Pages.Where(p => !_pageOrder.Contains(p)));
        BuildPages();

        _thresholds.Text = BoardJson.Print(BoardJson.Item(panel, "thresholds"));
        _hidden.Text = BoardJson.Print(BoardJson.Item(panel, "hidden_metrics"));
        _remote.IsOn = BoardJson.IsTrue(BoardJson.Item(BoardJson.Item(config, "kvm"), "enabled"));
        for (var i = 0; i < _usb.Length; ++i) _usb[i].IsChecked = BoardJson.IsTrue(BoardJson.Item(usb, BoardChoices.UsbOptions[i].Key));

        _micBefore = MicSettings.Read(config);
        _micDirectional.IsOn = _micBefore.Directional;
        _micAuto.IsOn = _micBefore.DenoiseAuto;
        _micStrength.Value = _micBefore.Strength;
        _micLayout.SelectedIndex = _micBefore.Key3Ref ? 1 : 0;
        _micPostfilter.SelectedIndex = _micBefore.Gtcrn ? 1 : 0;
        _micReport = MicReport.Read(data);
        _micRaw.Visibility = Visible(_micReport.RawOnly);
        _micNoGtcrn.Visibility = Visible(_micReport.GtcrnMissing);
        EnableAudioControls();
        _usbState.Text = BoardMessages.UsbSummary(data);
    }

    private static void SetChoice(ComboBox combo, IReadOnlyList<string> choices, string? value)
    {
        var index = BoardChoices.IndexOf(choices, value);
        if (index >= 0) combo.SelectedIndex = index;
        else if (combo.SelectedIndex < 0) combo.SelectedIndex = 0;
    }

    /// <summary>The page list: home pinned first; the others can be hidden and moved.</summary>
    private void BuildPages()
    {
        _pageList.Children.Clear();
        for (var i = 0; i < _pageOrder.Count; ++i)
        {
            var page = _pageOrder[i];
            var index = i;
            var label = BoardChoices.PageLabels[BoardChoices.IndexOf(BoardChoices.Pages, page)];
            var box = new CheckBox { Content = $"{label} ({page})", IsChecked = _pageShown.Contains(page), IsEnabled = page != "home", FontSize = 13, MinWidth = 0 };
            box.Checked += (_, _) => _pageShown.Add(page);
            box.Unchecked += (_, _) => _pageShown.Remove(page);
            var up = MoveButton("\uE70E", "Move up", index > 1, () => Move(index, -1));
            var down = MoveButton("\uE70D", "Move down", index > 0 && index < _pageOrder.Count - 1, () => Move(index, 1));
            var row = new Grid { ColumnSpacing = 4, MinHeight = 32 };
            row.ColumnDefinitions.Add(new() { Width = new(1, GridUnitType.Star) });
            row.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
            row.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
            Grid.SetColumn(up, 1);
            Grid.SetColumn(down, 2);
            row.Children.Add(box);
            row.Children.Add(up);
            row.Children.Add(down);
            _pageList.Children.Add(row);
        }
    }

    private static Button MoveButton(string glyph, string name, bool enabled, Action move)
    {
        var button = new Button { Style = Res("QuietButton"), Width = 32, Height = 30, Padding = new(0), IsEnabled = enabled, Content = new FontIcon { Glyph = glyph, FontSize = 12 } };
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(button, name);
        ToolTipService.SetToolTip(button, name);
        button.Click += (_, _) => move();
        return button;
    }

    private void Move(int index, int by)
    {
        var target = index + by;
        if (index < 1 || target < 1 || target >= _pageOrder.Count) return;
        (_pageOrder[index], _pageOrder[target]) = (_pageOrder[target], _pageOrder[index]);
        BuildPages();
    }

    private BoardForm Form() => new(
        double.IsNaN(_brightness.Value) ? null : (int)Math.Round(_brightness.Value),
        double.IsNaN(_sleep.Value) || _sleep.Value != Math.Floor(_sleep.Value) ? null : (int)_sleep.Value,
        _orientation.SelectedIndex, _language.SelectedIndex,
        [.. _pageOrder.Where(_pageShown.Contains)], _start.SelectedIndex, _thresholds.Text, _hidden.Text,
        _chordTap.SelectedIndex, _chordHold.SelectedIndex, _netMode.SelectedIndex,
        [.. _usb.Select(b => b.IsChecked == true)], _remote.IsOn, ReadMic());

    private MicSettings ReadMic() => new(_micDirectional.IsOn, _micAuto.IsOn, (int)_micStrength.Value,
                                         _micLayout.SelectedIndex == 1, _micPostfilter.SelectedIndex == 1);

    /// <summary>Grey the microphone controls the board cannot use for the selected audio path.</summary>
    private void EnableAudioControls()
    {
        var ready = _current is not null && !_busy;
        var (slider, autoBox, postfilter) = MicSettings.ControlsEnabled(_micDirectional.IsOn, _micAuto.IsOn, _micReport.GtcrnMissing);
        _micStrength.IsEnabled = slider && ready;
        _micAuto.IsEnabled = autoBox && ready;
        _micPostfilter.IsEnabled = postfilter && ready;
        ShowMicStrength();
    }

    private void ShowMicStrength() => _micValue.Text = _micReport.StrengthText(_micAuto.IsOn, (int)_micStrength.Value);

    /// <summary>For --shots: apply USB on the demo host and wait for its reconnect.</summary>
    internal async Task DemoApplyUsbAsync()
    {
        _usb[6].IsChecked = true;                 // USB serial
        await SaveAsync();
        await ApplyUsbAsync();
        for (var i = 0; i < 50 && _busy; ++i) await Task.Delay(100);
    }

    /// <summary>For --shots: wait until the demo board's settings are shown.</summary>
    internal async Task DemoReadAsync()
    {
        if (_current is null && !_busy) await RunAsync(Job.Get, "config.get");
        for (var i = 0; i < 50 && _busy; ++i) await Task.Delay(100);
    }
}
