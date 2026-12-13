using System.Text.Json.Nodes;
using KVMPanel.App.Services;
using KVMPanel.Host.Contracts.Board;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;

namespace KVMPanel.App.Views;

/// <summary>
/// KVMPanel: the board's settings over board.call (the old "KVMPanel USB 设置" window, companion_ui.c). The host holds
/// the login token; this page only sends the board methods and their fields.
/// </summary>
public sealed partial class BoardView : PageView
{
    private enum Job { Login, Password, Get, Save, Apply, Verify }

    private const int ReconnectWaitMs = 1400 + 12000 + 2000;     // the old verify window plus the host's own polling

    // Login
    private readonly Border _loginCard;
    private readonly TextBox _user = new() { Width = 220, MaxLength = 64 };
    private readonly PasswordBox _password = new() { Width = 220, MaxLength = 256 };
    private readonly PasswordBox _newPassword = new() { Width = 220, MaxLength = 256 };
    private readonly Grid _newPasswordRow;
    private readonly Button _loginButton, _passwordButton;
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
    private readonly Button _applyButton, _saveButton, _refreshButton, _logoutButton;
    private readonly ToggleSwitch _micDirectional = Toggle(), _micAuto = Toggle();
    private readonly Slider _micStrength = new() { Minimum = 0, Maximum = 100, StepFrequency = MicSettings.StrengthStep, SnapsTo = SliderSnapsTo.StepValues, Width = 200 };
    private readonly TextBlock _micValue = Line("", "BodyText");
    private readonly ComboBox _micLayout = Combo(BoardChoices.LayoutLabels, 220), _micPostfilter = Combo(BoardChoices.PostfilterLabels, 220);
    private readonly TextBlock _micRaw = Line("板端仅支持原始音频", "SubText"), _micNoGtcrn = Line("板端固件不含 GTCRN", "SubText");
    // Status line under both states
    private readonly TextBlock _status = Line(BoardMessages.Intro, "BodyText");

    private JsonNode? _current;            // config last read from the board; null = not signed in
    private MicSettings _micBefore = MicSettings.Defaults;
    private MicReport _micReport;
    private bool _busy, _needsPassword;
    private int _reconnectedBefore = -1;
    private CancellationTokenSource? _reconnectWait;

    public BoardView(Session session) : base(session)
    {
        // Status and session actions, always on top.
        var (statusCard, statusBody) = Card("KVMPanel 板端", "\uE7F4");
        statusBody.Children.Add(_status);
        _refreshButton = Action("刷新", () => RunAsync(Job.Get, "config.get"));
        _logoutButton = Action("退出登录", LogoutAsync);
        statusBody.Children.Add(Buttons(_refreshButton, _logoutButton));
        Stack.Children.Add(statusCard);

        // Login card
        (_loginCard, var login) = Card("登录", "\uE77B");
        _user.GotFocus += (s, _) => Look.HideClearButton((TextBox)s);
        login.Children.Add(Row("用户名", _user));
        login.Children.Add(Row("密码", _password));
        _newPasswordRow = Row("新密码", _newPassword);
        login.Children.Add(_newPasswordRow);
        _loginButton = Action("登录", LoginAsync, accent: true);
        _passwordButton = Action("修改出厂密码", ChangePasswordAsync, accent: true);
        login.Children.Add(Buttons(_loginButton, _passwordButton));
        _password.KeyDown += async (_, e) => { if (e.Key == Windows.System.VirtualKey.Enter && !_needsPassword) await LoginAsync(); };
        Stack.Children.Add(_loginCard);
        Stack.Children.Add(_settings);

        // Display
        var (display, displayBody) = Card("显示", "\uE7F8");
        displayBody.Children.Add(Row("方向", _orientation));
        _brightness.ValueChanged += (_, _) => _brightnessValue.Text = $"{_brightness.Value:0}%";
        var brightness = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 10 };
        _brightnessValue.Width = 44;
        brightness.Children.Add(_brightness);
        brightness.Children.Add(_brightnessValue);
        displayBody.Children.Add(Row("亮度", brightness));
        _sleep.GotFocus += Look.HideClearButton;
        displayBody.Children.Add(Row("离线息屏（分，0 为关闭）", _sleep));
        displayBody.Children.Add(Row("语言", _language));
        _settings.Children.Add(display);

        // Case keys: the up + down chord shortcuts
        var (keys, keysBody) = Card("机箱按键", "\uE765");
        keysBody.Children.Add(Row("上下同按", _chordTap));
        keysBody.Children.Add(Row("上下同按 2 秒", _chordHold));
        _settings.Children.Add(keys);

        // Pages
        var (pages, pagesBody) = Card("页面", "\uE8A9");
        pagesBody.Children.Add(Line("勾选要显示的页面并排列顺序。主页固定在首位，设置页固定在末尾。", "SubText"));
        pagesBody.Children.Add(_pageList);
        pagesBody.Children.Add(Row("启动页面", _start));
        _settings.Children.Add(pages);

        // Advanced
        var (advanced, advancedBody) = Card("高级", "\uE9E9");
        advancedBody.Children.Add(Line("告警阈值 JSON（对象，删除的项会清除板端阈值）", "BodyText"));
        advancedBody.Children.Add(_thresholds);
        advancedBody.Children.Add(Line("隐藏指标 JSON（数组）", "BodyText"));
        advancedBody.Children.Add(_hidden);
        _settings.Children.Add(advanced);

        // Remote KVM
        var (remote, remoteBody) = Card("远程 KVM", "\uE703");
        remoteBody.Children.Add(Row("启用远程 KVM", _remote));
        _settings.Children.Add(remote);

        // USB functions
        var (usb, usbBody) = Card("USB 功能", "\uECF0");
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
        usbBody.Children.Add(Row("网络模式", _netMode));
        _usbState.Foreground = Look.Get("FSub");
        usbBody.Children.Add(_usbState);
        _applyButton = Action("应用 USB", ApplyUsbAsync);
        usbBody.Children.Add(Buttons(_applyButton));
        _settings.Children.Add(usb);

        // Microphone array
        var (mic, micBody) = Card("麦克风阵列", "\uE720");
        micBody.Children.Add(_micRaw);
        _micDirectional.Toggled += (_, _) => EnableAudioControls();
        _micAuto.Toggled += (_, _) => EnableAudioControls();
        micBody.Children.Add(Row("启用指向性", _micDirectional));
        micBody.Children.Add(Row("自适应降噪", _micAuto));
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
        micBody.Children.Add(Row("降噪强度", strength));
        micBody.Children.Add(Row("麦克风配置", _micLayout));
        micBody.Children.Add(Row("后滤波", _micPostfilter));
        micBody.Children.Add(_micNoGtcrn);
        _settings.Children.Add(mic);

        // Save
        _saveButton = Action("保存设置", SaveAsync, accent: true);
        var (save, saveBody) = Card("保存", "\uE74E");
        saveBody.Children.Add(Line("只提交改动过的字段，其他客户端的修改会保留。", "SubText"));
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

    public bool SignedIn => _current is not null;

    public override void Shown()
    {
        // The host may hold a session from before this window opened.
        if (_current is null && !_busy && !_needsPassword && Session.Status?.Board.LoggedIn == true)
            _ = RunAsync(Job.Get, "config.get");
    }

    public override void Hidden()
    {
        _password.Password = "";
        _newPassword.Password = "";
    }

    /// <summary>enable_controls: what can be pressed in the current state.</summary>
    private void Update()
    {
        var ready = _current is not null && !_busy && !_needsPassword;
        _loginCard.Visibility = Visible(_current is null);
        _settings.Visibility = Visible(_current is not null);
        _loginButton.IsEnabled = !_busy && !_needsPassword;
        _loginButton.Visibility = Visible(!_needsPassword);
        _newPasswordRow.Visibility = _passwordButton.Visibility = Visible(_needsPassword);
        _passwordButton.IsEnabled = _needsPassword && !_busy;
        _refreshButton.IsEnabled = _saveButton.IsEnabled = _applyButton.IsEnabled = ready;
        _refreshButton.Visibility = _logoutButton.Visibility = Visible(_current is not null);
        _logoutButton.IsEnabled = !_busy;
        EnableAudioControls();
    }

    private async Task LoginAsync()
    {
        if (_busy || _needsPassword) return;
        var user = _user.Text;
        var password = _password.Password;
        _password.Password = "";
        if (user.Length == 0 || password.Length == 0)
        {
            _status.Text = BoardMessages.NeedLogin;
            return;
        }
        await RunAsync(Job.Login, "auth.login", new JsonObject { ["username"] = user, ["password"] = password });
    }

    /// <summary>A one-shot change of the factory password from this page.</summary>
    private async Task ChangePasswordAsync()
    {
        if (_busy) return;
        var old = _password.Password;
        var next = _newPassword.Password;
        _password.Password = "";
        _newPassword.Password = "";
        if (old.Length == 0 || next.Length == 0)
        {
            _status.Text = BoardMessages.NeedPasswords;
            return;
        }
        await RunAsync(Job.Password, "auth.password", new JsonObject { ["old"] = old, ["new"] = next });
    }

    private async Task LogoutAsync()
    {
        try { await Session.CallAsync(Host.Contracts.PipeProtocol.Methods.BoardLogout); }
        catch (HostException ex) { _status.Text = ex.Message; return; }
        _current = null;
        _needsPassword = false;
        _status.Text = BoardMessages.Intro;
        Update();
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
            // A login or password change the host answered with only the session: read the config as the old worker did.
            if (reply.Ok && job is (Job.Login or Job.Password) && !BoardJson.IsObject(BoardJson.Item(reply.Data, "config")))
                reply = BoardJson.IsTrue(BoardJson.Item(reply.Data, "must_change_password"))
                    ? BoardReply.Failure("password_change_required")
                    : BoardReply.Parse(await Session.BoardAsync("config.get"));
        }
        catch (HostException ex)
        {
            Receive(job, BoardReply.Failure(ex.Code), ex.Message);
            return;
        }
        finally
        {
            parameters?.Clear();      // drop the password strings with the request
        }
        Receive(job, reply, null);
    }

    private void Receive(Job job, BoardReply reply, string? hostMessage)
    {
        _busy = false;
        if (reply.Ok)
        {
            _needsPassword = false;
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
            switch (kind)
            {
                case BoardErrorKind.PasswordChange:
                    _needsPassword = true;
                    break;
                case BoardErrorKind.SignedOut:
                    _needsPassword = false;
                    _current = null;
                    break;
                case BoardErrorKind.Disconnected:
                    _needsPassword = false;
                    break;
            }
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
            var box = new CheckBox { Content = $"{label}（{page}）", IsChecked = _pageShown.Contains(page), IsEnabled = page != "home", FontSize = 13, MinWidth = 0 };
            box.Checked += (_, _) => _pageShown.Add(page);
            box.Unchecked += (_, _) => _pageShown.Remove(page);
            var up = MoveButton("\uE70E", "上移", index > 1, () => Move(index, -1));
            var down = MoveButton("\uE70D", "下移", index > 0 && index < _pageOrder.Count - 1, () => Move(index, 1));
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
        var ready = _current is not null && !_busy && !_needsPassword;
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
        _usb[6].IsChecked = true;                 // USB 串口
        await SaveAsync();
        await ApplyUsbAsync();
        for (var i = 0; i < 50 && _busy; ++i) await Task.Delay(100);
    }

    /// <summary>For --shots: sign in to the demo host.</summary>
    internal Task DemoLoginAsync()
    {
        _user.Text = "admin";
        _password.Password = "demo";
        return LoginAsync();
    }
}
