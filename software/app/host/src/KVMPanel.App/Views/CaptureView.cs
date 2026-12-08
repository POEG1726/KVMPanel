using KVMPanel.App.Services;
using KVMPanel.Host.Contracts;
using Microsoft.UI.Xaml.Controls;

namespace KVMPanel.App.Views;

/// <summary>采集: interval, collection groups, clipboard and the display KVM captures (the old settings window, main.c).</summary>
public sealed partial class CaptureView : SettingsPage
{
    private const string IntervalError = "采样间隔请输入 250–60000 毫秒。";
    private readonly NumberBox _interval = new() { Width = 120, Minimum = 250, Maximum = 60000, SmallChange = 250, ValidationMode = NumberBoxValidationMode.Disabled };
    private readonly ToggleSwitch[] _groups = new ToggleSwitch[HostRules.GroupNames.Length];
    private readonly ToggleSwitch _clipboard = Toggle();
    private readonly ComboBox _capture = Combo([], 320);
    private DisplayInfo[] _displays = [];
    private string _unavailable = "";

    public CaptureView(Session session) : base(session)
    {
        var timing = Section("采样", "\uE916");
        _interval.GotFocus += Look.HideClearButton;
        _interval.ValueChanged += async (_, e) =>
        {
            if (Filling || Settings is null) return;
            var value = e.NewValue;
            if (double.IsNaN(value) || value != Math.Floor(value) || value < 250 || value > 60000)
            {
                ShowError(IntervalError);
                Fill();
                return;
            }
            await SaveAsync(s => s with { IntervalMs = (int)value });
        };
        timing.Children.Add(Row("采样间隔（毫秒，250–60000）", _interval));

        var groups = Section("采集内容", "\uE9D9");
        for (var i = 0; i < _groups.Length; ++i)
        {
            var bit = 1u << i;
            var toggle = _groups[i] = Toggle();
            toggle.Toggled += async (_, _) => await SaveAsync(s => s with { Groups = toggle.IsOn ? s.Groups | bit : s.Groups & ~bit });
            groups.Children.Add(Row(HostRules.GroupNames[i], toggle));
        }

        var kvm = Section("KVM", "\uE7F4");
        _clipboard.Toggled += async (_, _) => await SaveAsync(s => s with { AllowClipboard = _clipboard.IsOn });
        kvm.Children.Add(Row("允许 KVM 读取剪贴板", _clipboard));
        _capture.SelectionChanged += async (_, _) =>
        {
            var index = _capture.SelectedIndex;
            if (Filling || index < 0) return;
            var id = index == 0 ? "" : index <= _displays.Length ? _displays[index - 1].Id : _unavailable;
            await SaveAsync(s => s with { CaptureMonitor = id });
        };
        kvm.Children.Add(Row("KVM 采集的显示器", _capture));
    }

    protected override async Task LoadAsync()
    {
        try { _displays = await Session.DisplaysAsync() ?? []; }
        catch (HostException) { _displays = []; }
    }

    protected override void FillControls(HostSettings settings)
    {
        _interval.Value = settings.IntervalMs;
        for (var i = 0; i < _groups.Length; ++i) _groups[i].IsOn = (settings.Groups & (1u << i)) != 0;
        _clipboard.IsOn = settings.AllowClipboard;

        // Keep the selected monitor ID when Windows reports a changed display arrangement.
        _capture.Items.Clear();
        _capture.Items.Add("主显示器（自动）");
        var selected = 0;
        for (var i = 0; i < _displays.Length; ++i)
        {
            var d = _displays[i];
            _capture.Items.Add($"{d.Name} ({d.Right - d.Left}×{d.Bottom - d.Top}, {d.Left},{d.Top})");
            if (string.Equals(settings.CaptureMonitor, d.Id, StringComparison.OrdinalIgnoreCase)) selected = i + 1;
        }
        _unavailable = "";
        if (selected == 0 && settings.CaptureMonitor.Length > 0)
        {
            _unavailable = settings.CaptureMonitor;
            _capture.Items.Add("已保存的显示器（当前未连接）");
            selected = _displays.Length + 1;
        }
        _capture.SelectedIndex = selected;
    }
}
