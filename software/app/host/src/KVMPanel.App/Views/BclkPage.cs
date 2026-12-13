using KVMPanel.App.Services;
using KVMPanel.Host.Contracts;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace KVMPanel.App.Views;

/// <summary>BCLK: MS-7E92 CPU clock control (the old "KVMPanel BCLK 设置" window, bclk_ui.c). Shown only when compiled in.</summary>
public sealed partial class BclkPage : PageView
{
    private const string Title = "KVMPanel BCLK";
    private const ushort Base = 10000;                         // SIT_BCLK_BASE, 100.00 MHz
    private readonly TextBlock _readings = Line("", "BodyText"), _result = Line("", "BodyText");
    private readonly Button _monitor, _set, _apply, _stop;
    private readonly ToggleSwitch _allow = Toggle(), _ramp = Toggle(), _auto = Toggle();
    private readonly TextBox _target = Field(), _low = Field(), _high = Field(), _step = Field(), _delay = Field();
    private readonly TextBox _base = Field(), _middle = Field(), _boost = Field(), _midLoad = Field(), _highLoad = Field();
    private readonly TextBox _hysteresis = Field(), _temperature = Field(), _power = Field(), _dwell = Field();
    private readonly Microsoft.UI.Dispatching.DispatcherQueueTimer _timer;
    private BclkView? _view;
    private bool _wasArmed, _wasAuto, _filled;

    public BclkPage(Session session) : base(session)
    {
        var state = Section("Readings", "\uE9D9");
        state.Children.Add(_readings);
        _monitor = Action("Start read-only monitor", ToggleMonitorAsync);
        state.Children.Add(Buttons(_monitor));

        var target = Section("Target clock", "\uE945");
        target.Children.Add(Row("Allow BCLK adjustment", _allow, "This run only; takes effect when settings are saved."));
        target.Children.Add(Row("Target clock (MHz)", _target));
        _set = Action("Apply target clock", SetAsync, accent: true);
        target.Children.Add(Buttons(_set));
        target.Children.Add(_result);

        var policy = Section("Policy", "\uE713");
        policy.Children.Add(Row("Ramp to target clock", _ramp));
        policy.Children.Add(Row("Lower limit (MHz)", _low));
        policy.Children.Add(Row("Upper limit (MHz)", _high));
        policy.Children.Add(Row("Step (MHz)", _step));
        policy.Children.Add(Row("Step interval (ms)", _delay));

        var automatic = Section("Automatic mode", "\uE9E9");
        automatic.Children.Add(Row("Automatic mode (by CPU load)", _auto));
        automatic.Children.Add(Row("Base level (MHz)", _base));
        automatic.Children.Add(Row("Middle level (MHz)", _middle));
        automatic.Children.Add(Row("High level (MHz)", _boost));
        automatic.Children.Add(Row("Middle level load threshold (%)", _midLoad));
        automatic.Children.Add(Row("High level load threshold (%)", _highLoad));
        automatic.Children.Add(Row("Load hysteresis (points)", _hysteresis));
        automatic.Children.Add(Row("Temperature limit (°C)", _temperature));
        automatic.Children.Add(Row("PPT limit (W)", _power));
        automatic.Children.Add(Row("Minimum dwell (s)", _dwell));

        var actions = Section("Actions", "\uE7BA");
        _apply = Action("Save settings", ApplyAsync, accent: true);
        _stop = Action("Emergency stop and revoke", StopAsync);
        _stop.Style = Res("DangerButton");
        foreach (var key in new[] { "ButtonBackground", "ButtonBackgroundPointerOver", "ButtonBackgroundPressed" })
            _stop.Resources[key] = new Microsoft.UI.Xaml.Media.SolidColorBrush(key.EndsWith("Pressed") ? Windows.UI.Color.FromArgb(255, 0xB9, 0x1C, 0x1C)
                : key.EndsWith("Over") ? Windows.UI.Color.FromArgb(255, 0xEF, 0x44, 0x44) : Windows.UI.Color.FromArgb(255, 0xDC, 0x26, 0x26));
        foreach (var key in new[] { "ButtonForeground", "ButtonForegroundPointerOver", "ButtonForegroundPressed" })
            _stop.Resources[key] = new Microsoft.UI.Xaml.Media.SolidColorBrush(Microsoft.UI.Colors.White);
        actions.Children.Add(Buttons(_apply, _stop));
        actions.Children.Add(Line("Emergency stop revokes adjustment permission at once and stops automatic mode.", "SubText"));

        _timer = DispatcherQueue.CreateTimer();
        _timer.Interval = TimeSpan.FromMilliseconds(350);
        _timer.Tick += async (_, _) => await RefreshAsync();
    }

    private static TextBox Field()
    {
        var box = new TextBox { Width = 112, MaxLength = 8, FontSize = 13 };
        box.GotFocus += (s, _) => Look.HideClearButton((TextBox)s);
        return box;
    }

    public override async void Shown()
    {
        _filled = false;
        await RefreshAsync();
        _timer.Start();
    }

    public override void Hidden() => _timer.Stop();

    private static string Mhz(uint value) => $"{value / 100}.{value % 100:00}";

    /// <summary>The C read_number: whole digits, and for MHz one optional "." with one or two digits; at most 65535.</summary>
    internal static bool TryRead(string text, bool mhz, out uint result)
    {
        result = 0;
        var i = 0;
        uint whole = 0, fraction = 0, digits = 0;
        while (i < text.Length && text[i] is >= '0' and <= '9')
        {
            whole = whole * 10 + (uint)(text[i++] - '0');
            ++digits;
            if (whole > 65535) return false;
        }
        if (digits == 0) return false;
        if (mhz && i < text.Length && text[i] == '.')
        {
            ++i;
            if (i >= text.Length || text[i] is < '0' or > '9') return false;
            fraction = (uint)(text[i++] - '0') * 10;
            if (i < text.Length && text[i] is >= '0' and <= '9') fraction += (uint)(text[i++] - '0');
        }
        result = mhz ? whole * 100 + fraction : whole;
        return i == text.Length && result <= 65535;
    }

    private static readonly Dictionary<string, string> Errors = new()
    {
        ["ok"] = "OK", ["unsupported_board"] = "Only MSI MS-7E92 Rev 2 / 5.A12 is supported", ["write_disabled"] = "Clock adjustment is not allowed in this session",
        ["mutex_unavailable"] = "Shared bus lock unavailable or timed out", ["provider_io"] = "Port, driver or settings access failed", ["ec_busy"] = "Bus or clock task busy",
        ["ec_timeout"] = "EC transaction timed out", ["ec_status"] = "EC returned an error status", ["chip_id"] = "Invalid SiTime probe bytes",
        ["eclk1_required"] = "Use eCLK1 in the BIOS and check the CMOS/FCH readings", ["cpu_window_unavailable"] = "CPU divider window unreadable",
        ["out_of_range"] = "Value out of range or invalid automatic levels", ["readback_mismatch"] = "Divider readback mismatch", ["cancelled"] = "Operation stopped",
        ["not_divider_mode"] = "CPU divider window unreadable",
    };

    private static string ErrorText(string? name) => name is not null && Errors.TryGetValue(name, out var text) ? text : "Unknown error";

    private Task AlertAsync(string error) => error == "ok" ? Task.CompletedTask : Dialogs.AlertAsync(XamlRoot, Title, ErrorText(error));

    /// <summary>A refused request: its error name when the host gives one, otherwise the host's own message.</summary>
    private Task AlertAsync(HostException ex) =>
        Errors.ContainsKey(ex.Message) ? AlertAsync(ex.Message) : Errors.ContainsKey(ex.Code) ? AlertAsync(ex.Code)
        : Dialogs.AlertAsync(XamlRoot, Title, ex.Message.Length > 0 ? ex.Message : ErrorText(ex.Code));

    private async Task ActAsync(string action, uint? target = null)
    {
        try { Apply(await Session.BclkActionAsync(action, target)); }
        catch (HostException ex) { await AlertAsync(ex); }
    }

    private async Task ToggleMonitorAsync()
    {
        if (_view is null) return;
        try { Apply(await Session.BclkActionAsync(_view.Monitoring ? "monitor_off" : "monitor_on")); }
        catch (HostException) { await AlertAsync("ec_busy"); }
    }

    private async Task SetAsync()
    {
        if (TryRead(_target.Text, true, out var target)) await ActAsync("set", target);
        else await AlertAsync("out_of_range");
    }

    private async Task StopAsync()
    {
        _allow.IsOn = false;
        _auto.IsOn = false;
        await ActAsync("disarm");
    }

    private async Task ApplyAsync()
    {
        var arm = _allow.IsOn;
        var automatic = _auto.IsOn;
        if (!arm) await ActAsync("disarm");
        var fields = new (TextBox Box, bool Mhz)[]
        {
            (_low, true), (_high, true), (_step, true), (_delay, false), (_base, true), (_middle, true), (_boost, true),
            (_midLoad, false), (_highLoad, false), (_hysteresis, false), (_temperature, false), (_power, false), (_dwell, false),
        };
        var values = new uint[fields.Length];
        for (var i = 0; i < fields.Length; ++i)
        {
            if (!TryRead(fields[i].Box.Text, fields[i].Mhz, out values[i]))
            {
                fields[i].Box.Focus(FocusState.Programmatic);
                await AlertAsync("out_of_range");
                return;
            }
        }
        BclkView? snapshot;
        try { snapshot = await Session.BclkAsync(); }
        catch (HostException ex) { await AlertAsync(ex); return; }
        if (snapshot is null) return;
        if (arm && snapshot.Clock.Error == "not_divider_mode")
        {
            await AlertAsync("not_divider_mode");
            return;
        }
        if ((arm && !snapshot.Armed) || (automatic && !snapshot.Automatic))
        {
            var prompt = automatic
                ? "Automatic mode changes the CPU BCLK by the levels on this page and may make the system unstable. Allow automatic adjustment for this run only?"
                : "Changing the CPU BCLK while running may make the system unstable. Allow adjustment for this run only?";
            if (!await Dialogs.ConfirmAsync(XamlRoot, Title, prompt, "Yes")) return;
        }
        var settings = new BclkSettings(
            new BclkPolicy(snapshot.Settings.Policy.Allowed, _ramp.IsOn, values[0], values[1], values[2], values[3]),
            new BclkAuto(values[4], values[5], values[6], values[7], values[8], values[9], values[10], values[11], values[12]));
        try { Apply(await Session.BclkConfigureAsync(new BclkConfigureParams(settings, arm, automatic))); }
        catch (HostException ex) { await AlertAsync(ex); }
    }

    private async Task RefreshAsync()
    {
        try { Apply(await Session.BclkAsync()); }
        catch (HostException) { }
    }

    private void Apply(BclkView? view)
    {
        if (view is null) return;
        _view = view;
        if (!_filled)
        {
            _filled = true;
            var p = view.Settings.Policy;
            var a = view.Settings.Automatic;
            _target.Text = Mhz(Base);
            _low.Text = Mhz(p.Low);
            _high.Text = Mhz(p.High);
            _step.Text = Mhz(p.Step);
            _delay.Text = p.DelayMs.ToString();
            _base.Text = Mhz(a.Base);
            _middle.Text = Mhz(a.Middle);
            _boost.Text = Mhz(a.High);
            _midLoad.Text = a.LoadMiddle.ToString();
            _highLoad.Text = a.LoadHigh.ToString();
            _hysteresis.Text = a.Hysteresis.ToString();
            _temperature.Text = a.Temperature.ToString();
            _power.Text = a.Power.ToString();
            _dwell.Text = a.DwellSeconds.ToString();
            _allow.IsOn = view.Armed;
            _ramp.IsOn = p.Ramp;
            _auto.IsOn = view.Automatic;
            _wasArmed = view.Armed;
            _wasAuto = view.Automatic;
        }
        Show(view);
    }

    private void Show(BclkView v)
    {
        var c = v.Clock;
        var direct = c.Error == "not_divider_mode";
        var sit = c.Mhz is { } mhz && mhz > 0 ? $"{mhz:0.000} MHz" : "—";
        var fch = v.FchMhz is { } f && double.IsFinite(f) ? $"{f:0.000} MHz" : "—";
        var id = c.IdValid ? $"{(c.ChipId >> 8) & 0xFF:X2} {c.ChipId & 0xFF:X2}" : "—";
        var mode = c.Eclk1 ? (c.WriteRoute ? "eCLK1" : "eCLK1, route unverified") : c.CmosValid ? "Auto / eCLK0" : "Unknown";
        var comparison = c.Mhz is { } s && s > 0 && v.FchMhz is { } fm && double.IsFinite(fm)
            ? (Math.Abs(s - fm) <= 0.1 ? "    Difference ≤ 0.10 MHz" : "    Difference > 0.10 MHz") : "";
        var detail = direct ? "—" : v.CheckedMs == 0 ? "Not read" : c.Error == "ok" ? "Read" : ErrorText(c.Error);
        _readings.Text = $"SiTime {id}    Mode {mode}    {(v.Busy ? "Working…" : detail)}\n" +
                         $"CPU divider {sit}    FCH PLL {fch}{comparison}\n" +
                         (!v.Supported ? "BCLK adjustment not supported on this PC" : direct ? "" : v.Armed ? "Adjustment allowed for this run" : "Adjustment not allowed") +
                         (v.Automatic ? "    Automatic mode running" : "") + (v.Protection ? " (protection level)" : "");

        if (v.LastTarget != 0 || v.LastError != "ok")
        {
            var rollback = v.LastRecovery == "restored" ? "    Rolled back" : v.LastRecovery is "failed" or "restore_failed" ? "    Rollback unconfirmed" : "";
            _result.Text = $"Last target {Mhz(v.LastTarget)} MHz    Readback {sit}\n{ErrorText(v.LastError)}{rollback}    EC {c.EcStatus:X2}" +
                           (v.LogFailed ? "    Log file write failed" : "");
        }
        _result.Visibility = Visible(_result.Text.Length > 0);
        _monitor.Content = v.Monitoring ? "Stop read-only monitor" : "Start read-only monitor";
        _monitor.IsEnabled = v.Monitoring || !v.Busy;
        _set.IsEnabled = v.Armed && !v.Busy && !direct;
        if (_wasArmed && !v.Armed) _allow.IsOn = false;
        if (_wasAuto && !v.Automatic) _auto.IsOn = false;
        _wasArmed = v.Armed;
        _wasAuto = v.Automatic;
    }
}
