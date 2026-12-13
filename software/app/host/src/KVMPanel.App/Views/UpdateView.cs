using KVMPanel.App.Services;
using KVMPanel.Host.Contracts;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace KVMPanel.App.Views;

/// <summary>升级: Download/COMM USB update (the old "KVMPanel USB 升级" window, usb_update_ui.c).</summary>
public sealed partial class UpdateView : PageView
{
    private const string Unknown = "Choose an app package (.tar) or a system package (.kvs).";
    private static readonly string[] Stages = ["digest", "authorize", "connect", "upload", "verify", "install", "restore"];
    private static readonly string[] Labels =
    [
        "Computing package SHA-256", "Requesting update mode over HID",
        "Waiting for the WinUSB update interface", "Sending the package over USB 2.0 High-Speed bulk",
        "Board is verifying the package", "Board is installing the package", "Waiting for normal USB to return",
    ];

    private readonly TextBox _path = new() { IsReadOnly = true, Width = 360, FontSize = 13 };
    private readonly Button _browse, _start, _cancel;
    private readonly ProgressBar _progress = new() { Maximum = 100, Height = 6, Margin = new(0, 6, 0, 2) };
    private readonly TextBlock _status = Line("Choose an update package.", "BodyText");
    private bool _running, _cancelled;
    private string _startedPath = "";

    public UpdateView(Session session) : base(session)
    {
        var card = Section("USB update", "\uE896");
        card.Children.Add(Line("Connect Download/COMM. Keyboard, mouse, audio, virtual media and other normal USB functions drop out during the update.", "SubText"));
        _browse = Action("Browse…", BrowseAsync);
        var line = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
        line.Children.Add(_path);
        line.Children.Add(_browse);
        card.Children.Add(Row("Package", line));

        var (progressCard, progress) = Card("Progress", "\uE9F5");
        progress.Children.Add(_progress);
        progress.Children.Add(_status);
        _progress.Background = Look.Get("FLine");
        _start = Action("Start update", StartAsync, accent: true);
        _cancel = Action("Cancel", CancelAsync);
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

    /// <summary>For --shots: start a fake system update on the demo host.</summary>
    internal Task DemoStartAsync()
    {
        _path.Text = @"D:\KVMPanel\kvmpanel-system-demo.kvs";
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
        _path.IsEnabled = _browse.IsEnabled = !running;
        _start.IsEnabled = !running;
        _cancel.IsEnabled = running;
        _cancel.Content = "Cancel";
    }

    /// <summary>Choose either of the board-supported package formats.</summary>
    private Task BrowseAsync()
    {
        var owner = WinRT.Interop.WindowNative.GetWindowHandle(App.Window);
        var path = FilePicker.Open(owner,
            [("KVMPanel update package (*.tar;*.kvs)", "*.tar;*.kvs"), ("App package (*.tar)", "*.tar"), ("System package (*.kvs)", "*.kvs")],
            "Choose a KVMPanel update package", _path.Text, out var failed);
        if (path is not null)
        {
            if (TypeOf(path) == Package.Unknown) _status.Text = Unknown;
            else _path.Text = path;
        }
        else if (failed)
        {
            _status.Text = "Windows could not open the file picker.";
        }
        return Task.CompletedTask;
    }

    private async Task StartAsync()
    {
        if (_running) return;
        var path = _path.Text;
        if (TypeOf(path) == Package.Unknown)
        {
            _status.Text = Unknown;
            return;
        }
        _startedPath = path;
        _cancelled = false;
        Busy(true);
        _progress.Value = 0;
        _status.Text = "Reading the package…";
        try
        {
            await Session.CallAsync(PipeProtocol.Methods.UpdateStart,
                Session.Element(new UpdateStartParams(path), ContractsJsonContext.Default.UpdateStartParams));
        }
        catch (HostException ex)
        {
            Busy(false);
            _status.Text = ex.Message.Length > 0 ? ex.Message : "Could not start the update.";
        }
    }

    private async Task CancelAsync()
    {
        if (!_running) return;
        _cancelled = true;
        _cancel.IsEnabled = false;
        _status.Text = "Stopping the USB transfer…";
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
        if (stage >= 4) _cancel.Content = "Stop waiting";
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
                ? "System update written to the spare slot. Restart KVMPanel to switch to it."
                : "App update done. The board confirmed the new version started.";
        }
        var text = headline;
        if (u.Uncertain) text += "\nThe board may still be verifying or installing. Check the result before retrying.";
        text += u.RestorePending ? "\nNormal USB has not reconnected yet. Wait for the board before going on." : ok ? "\nKVMPanel is back in normal USB mode." : "";
        if (ok && !string.IsNullOrEmpty(u.Stc)) text += "\n" + u.Stc;
        _status.Text = text;
    }
}
