using KVMPanel.App.Services;
using KVMPanel.Host.Contracts;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace KVMPanel.App.Views;

/// <summary>升级: Download/COMM USB update (the old "KVMPanel USB 升级" window, usb_update_ui.c).</summary>
public sealed partial class UpdateView : PageView
{
    private const string Unknown = "请选择应用升级包（.tar）或系统升级包（.kvs）。";
    private static readonly string[] Stages = ["digest", "authorize", "connect", "upload", "verify", "install", "restore"];
    private static readonly string[] Labels =
    [
        "正在计算升级包 SHA-256", "正在通过 HID 登录并申请升级模式",
        "等待 WinUSB 升级接口", "正在通过 USB 2.0 High-Speed Bulk 发送升级包",
        "板端正在校验升级包", "板端正在安装升级包", "等待恢复普通 USB 功能",
    ];

    private readonly TextBox _user = new() { Text = "admin", MaxLength = 64, Width = 280 };
    private readonly PasswordBox _password = new() { MaxLength = 256, Width = 280 };
    private readonly TextBox _path = new() { IsReadOnly = true, Width = 360, FontSize = 13 };
    private readonly Button _browse, _start, _cancel;
    private readonly ProgressBar _progress = new() { Maximum = 100, Height = 6, Margin = new(0, 6, 0, 2) };
    private readonly TextBlock _status = Line("请选择升级包，并输入有更新权限的 KVMPanel 账号和密码。", "BodyText");
    private bool _running, _cancelled;
    private string _startedPath = "";

    public UpdateView(Session session) : base(session)
    {
        var card = Section("USB 升级", "\uE896");
        card.Children.Add(Line("连接 Download/COMM。升级期间键鼠、音频、虚拟介质及其它普通 USB 功能会暂时断开。", "SubText"));
        _user.GotFocus += (s, _) => Look.HideClearButton((TextBox)s);
        card.Children.Add(Row("KVMPanel 账号", _user));
        card.Children.Add(Row("密码", _password));
        _browse = Action("浏览…", BrowseAsync);
        var line = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        line.Children.Add(_path);
        line.Children.Add(_browse);
        card.Children.Add(Row("升级包", line));

        var (progressCard, progress) = Card("进度", "\uE9F5");
        progress.Children.Add(_progress);
        progress.Children.Add(_status);
        _progress.Background = Look.Get("FLine");
        _start = Action("开始升级", StartAsync, accent: true);
        _cancel = Action("取消", CancelAsync);
        _cancel.IsEnabled = false;
        progress.Children.Add(Buttons(_start, _cancel));
        Stack.Children.Add(progressCard);

        session.UpdateChanged += () => { if (Session.Update is { } u) Show(u); };
    }

    public override void Shown()
    {
        // The window may open while an update already runs.
        if (!_running && Session.Status?.Update is { Running: true } running) Show(running);
    }

    public override void Hidden() => _password.Password = "";

    /// <summary>For --shots: start a fake system update on the demo host.</summary>
    internal Task DemoStartAsync()
    {
        _path.Text = @"D:\KVMPanel\kvmpanel-system-demo.kvs";
        _password.Password = "demo";
        return StartAsync();
    }

    private enum Package { Unknown, App, System }

    private static Package TypeOf(string path) => Path.GetExtension(path).ToLowerInvariant() switch
    {
        ".tar" => Package.App,
        ".kvs" => Package.System,
        _ => Package.Unknown,
    };

    private void Busy(bool running)
    {
        _running = running;
        _user.IsEnabled = _path.IsEnabled = _browse.IsEnabled = _password.IsEnabled = !running;
        _start.IsEnabled = !running;
        _cancel.IsEnabled = running;
        _cancel.Content = "取消";
    }

    /// <summary>Choose either of the board-supported package formats.</summary>
    private Task BrowseAsync()
    {
        var owner = WinRT.Interop.WindowNative.GetWindowHandle(App.Window);
        var path = FilePicker.Open(owner,
            [("KVMPanel 升级包 (*.tar;*.kvs)", "*.tar;*.kvs"), ("应用升级包 (*.tar)", "*.tar"), ("系统升级包 (*.kvs)", "*.kvs")],
            "选择 KVMPanel 升级包", _path.Text, out var failed);
        if (path is not null)
        {
            if (TypeOf(path) == Package.Unknown) _status.Text = Unknown;
            else _path.Text = path;
        }
        else if (failed)
        {
            _status.Text = "Windows 无法打开升级包选择窗口。";
        }
        return Task.CompletedTask;
    }

    private async Task StartAsync()
    {
        if (_running) return;
        var path = _path.Text;
        var user = _user.Text;
        var password = _password.Password;
        _password.Password = "";
        if (TypeOf(path) == Package.Unknown)
        {
            _status.Text = Unknown;
            return;
        }
        if (user.Length == 0 || password.Length == 0)
        {
            _status.Text = "请输入 KVMPanel 账号和密码。";
            return;
        }
        _startedPath = path;
        _cancelled = false;
        Busy(true);
        _progress.Value = 0;
        _status.Text = "正在读取升级包…";
        try
        {
            await Session.CallAsync(PipeProtocol.Methods.UpdateStart,
                Session.Element(new UpdateStartParams(path, user, password), ContractsJsonContext.Default.UpdateStartParams));
        }
        catch (HostException ex)
        {
            Busy(false);
            _status.Text = ex.Message.Length > 0 ? ex.Message : "无法启动升级任务。";
        }
    }

    private async Task CancelAsync()
    {
        if (!_running) return;
        _cancelled = true;
        _cancel.IsEnabled = false;
        _status.Text = "正在停止 USB 传输…";
        try { await Session.CallAsync(PipeProtocol.Methods.UpdateCancel); }
        catch (HostException ex) { _status.Text = ex.Message; }
    }

    private void Show(UpdateProgress u)
    {
        if (u.Running)
        {
            if (!_running) Busy(true);
            Progress(u);
        }
        else if (_running && u.Stage is "done" or "failed" or "cancelled")
        {
            Done(u);
        }
    }

    private void Progress(UpdateProgress u)
    {
        var stage = Array.IndexOf(Stages, u.Stage);
        if (stage < 0) return;
        var text = stage is 0 or 3 ? $"{Labels[stage]} · {u.Percent}%" : $"{Labels[stage]}…";
        if (stage >= 4) _cancel.Content = "停止等待";
        if (stage == 6) _cancel.IsEnabled = false;
        else _progress.Value = Math.Clamp(u.Percent, 0, 100);
        if (stage == 6 || !_cancelled) _status.Text = text;
    }

    /// <summary>Report transfer/install status separately from restoration of the normal USB profile.</summary>
    private void Done(UpdateProgress u)
    {
        Busy(false);
        var ok = u.Stage == "done";
        var headline = u.Message;
        if (ok)
        {
            _progress.Value = 100;
            headline = TypeOf(_startedPath) == Package.System
                ? "系统升级已写入备用槽。重启 KVMPanel 后切换系统。"
                : "应用升级完成，板端已确认新版本启动。";
        }
        var text = headline;
        if (u.Uncertain) text += "\n板端可能仍在校验或安装。确认结果后再重试。";
        text += u.RestorePending ? "\n普通 USB 功能尚未重连，等待板端恢复后再操作。" : ok ? "\nKVMPanel 已恢复普通 USB 模式。" : "";
        if (ok && !string.IsNullOrEmpty(u.Stc)) text += "\n" + u.Stc;
        _status.Text = text;
    }
}
