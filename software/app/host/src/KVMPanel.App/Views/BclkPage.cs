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
        var state = Section("读数", "\uE9D9");
        state.Children.Add(_readings);
        _monitor = Action("启动只读监视", ToggleMonitorAsync);
        state.Children.Add(Buttons(_monitor));

        var target = Section("目标频率", "\uE945");
        target.Children.Add(Row("允许调节 BCLK", _allow, "仅本次运行有效；保存设置时生效。"));
        target.Children.Add(Row("目标频率 (MHz)", _target));
        _set = Action("应用目标频率", SetAsync, accent: true);
        target.Children.Add(Buttons(_set));
        target.Children.Add(_result);

        var policy = Section("策略", "\uE713");
        policy.Children.Add(Row("渐变到目标频率", _ramp));
        policy.Children.Add(Row("下限 (MHz)", _low));
        policy.Children.Add(Row("上限 (MHz)", _high));
        policy.Children.Add(Row("步长 (MHz)", _step));
        policy.Children.Add(Row("步间隔 (ms)", _delay));

        var automatic = Section("自动模式", "\uE9E9");
        automatic.Children.Add(Row("自动模式（按 CPU 负载）", _auto));
        automatic.Children.Add(Row("基础档 (MHz)", _base));
        automatic.Children.Add(Row("中档 (MHz)", _middle));
        automatic.Children.Add(Row("高档 (MHz)", _boost));
        automatic.Children.Add(Row("中档负载门槛 (%)", _midLoad));
        automatic.Children.Add(Row("高档负载门槛 (%)", _highLoad));
        automatic.Children.Add(Row("负载滞回（百分点）", _hysteresis));
        automatic.Children.Add(Row("温度上限 (°C)", _temperature));
        automatic.Children.Add(Row("PPT 上限 (W)", _power));
        automatic.Children.Add(Row("最短驻留 (s)", _dwell));

        var actions = Section("操作", "\uE7BA");
        _apply = Action("保存设置", ApplyAsync, accent: true);
        _stop = Action("急停并撤销授权", StopAsync);
        _stop.Style = Res("DangerButton");
        foreach (var key in new[] { "ButtonBackground", "ButtonBackgroundPointerOver", "ButtonBackgroundPressed" })
            _stop.Resources[key] = new Microsoft.UI.Xaml.Media.SolidColorBrush(key.EndsWith("Pressed") ? Windows.UI.Color.FromArgb(255, 0xB9, 0x1C, 0x1C)
                : key.EndsWith("Over") ? Windows.UI.Color.FromArgb(255, 0xEF, 0x44, 0x44) : Windows.UI.Color.FromArgb(255, 0xDC, 0x26, 0x26));
        foreach (var key in new[] { "ButtonForeground", "ButtonForegroundPointerOver", "ButtonForegroundPressed" })
            _stop.Resources[key] = new Microsoft.UI.Xaml.Media.SolidColorBrush(Microsoft.UI.Colors.White);
        actions.Children.Add(Buttons(_apply, _stop));
        actions.Children.Add(Line("急停立即撤销调节授权并停止自动模式。", "SubText"));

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
        ["ok"] = "成功", ["unsupported_board"] = "仅支持 MSI MS-7E92 Rev 2 / 5.A12", ["write_disabled"] = "本次会话未允许调频",
        ["mutex_unavailable"] = "共享总线互斥不可用或超时", ["provider_io"] = "端口、驱动或设置访问失败", ["ec_busy"] = "总线或调频任务忙",
        ["ec_timeout"] = "EC 事务超时", ["ec_status"] = "EC 返回错误状态", ["chip_id"] = "SiTime 探测字节无效",
        ["eclk1_required"] = "请在 BIOS 使用 eCLK1，并检查 CMOS/FCH 读数", ["cpu_window_unavailable"] = "CPU 分频窗口不可读",
        ["out_of_range"] = "数值超出范围或自动档位配置无效", ["readback_mismatch"] = "分频读回不一致", ["cancelled"] = "操作已停止",
        ["not_divider_mode"] = "CPU 分频窗口不可读",
    };

    private static string ErrorText(string? name) => name is not null && Errors.TryGetValue(name, out var text) ? text : "未知错误";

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
                ? "自动模式会按本页档位改变 CPU BCLK，可能导致系统不稳定。仅在本次运行允许自动调节？"
                : "运行中调节 CPU BCLK 可能导致系统不稳定。仅在本次运行允许调节？";
            if (!await Dialogs.ConfirmAsync(XamlRoot, Title, prompt, "是")) return;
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
        var mode = c.Eclk1 ? (c.WriteRoute ? "eCLK1" : "eCLK1，路由待核") : c.CmosValid ? "Auto / eCLK0" : "未知";
        var comparison = c.Mhz is { } s && s > 0 && v.FchMhz is { } fm && double.IsFinite(fm)
            ? (Math.Abs(s - fm) <= 0.1 ? "    差值 ≤ 0.10 MHz" : "    差值 > 0.10 MHz") : "";
        var detail = direct ? "—" : v.CheckedMs == 0 ? "未读取" : c.Error == "ok" ? "已读取" : ErrorText(c.Error);
        _readings.Text = $"SiTime {id}    模式 {mode}    {(v.Busy ? "处理中…" : detail)}\n" +
                         $"CPU 分频 {sit}    FCH PLL {fch}{comparison}\n" +
                         (!v.Supported ? "本机不支持 BCLK 调节" : direct ? "" : v.Armed ? "本次运行允许调节" : "调节未授权") +
                         (v.Automatic ? "    自动模式运行中" : "") + (v.Protection ? "（保护档）" : "");

        if (v.LastTarget != 0 || v.LastError != "ok")
        {
            var rollback = v.LastRecovery == "restored" ? "    已回滚" : v.LastRecovery is "failed" or "restore_failed" ? "    回滚未确认" : "";
            _result.Text = $"上次目标 {Mhz(v.LastTarget)} MHz    读回 {sit}\n{ErrorText(v.LastError)}{rollback}    EC {c.EcStatus:X2}" +
                           (v.LogFailed ? "    日志文件写入失败" : "");
        }
        _result.Visibility = Visible(_result.Text.Length > 0);
        _monitor.Content = v.Monitoring ? "停止只读监视" : "启动只读监视";
        _monitor.IsEnabled = v.Monitoring || !v.Busy;
        _set.IsEnabled = v.Armed && !v.Busy && !direct;
        if (_wasArmed && !v.Armed) _allow.IsOn = false;
        if (_wasAuto && !v.Automatic) _auto.IsOn = false;
        _wasArmed = v.Armed;
        _wasAuto = v.Automatic;
    }
}
