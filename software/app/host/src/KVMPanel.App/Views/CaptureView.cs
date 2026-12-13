using KVMPanel.App.Services;
using KVMPanel.Host.Contracts;
using Microsoft.UI.Xaml.Controls;

namespace KVMPanel.App.Views;

/// <summary>采集: interval, collection groups and the clipboard (the old settings window, main.c). KVM always maps onto the
/// primary display, since the board has a single HDMI input.</summary>
public sealed partial class CaptureView : SettingsPage
{
    private const string IntervalError = "Enter a sampling interval of 250–60000 ms.";
    private readonly NumberBox _interval = new() { Width = 120, Minimum = 250, Maximum = 60000, SmallChange = 250, ValidationMode = NumberBoxValidationMode.Disabled };
    private readonly ToggleSwitch[] _groups = new ToggleSwitch[HostRules.GroupNames.Length];
    private readonly ToggleSwitch _clipboard = Toggle();

    public CaptureView(Session session) : base(session)
    {
        var timing = Section("Sampling", "");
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
        timing.Children.Add(Row("Sampling interval (ms, 250–60000)", _interval));

        var groups = Section("Metrics", "");
        for (var i = 0; i < _groups.Length; ++i)
        {
            var bit = 1u << i;
            var toggle = _groups[i] = Toggle();
            toggle.Toggled += async (_, _) => await SaveAsync(s => s with { Groups = toggle.IsOn ? s.Groups | bit : s.Groups & ~bit });
            groups.Children.Add(Row(HostRules.GroupNames[i], toggle));
        }

        var kvm = Section("KVM", "");
        _clipboard.Toggled += async (_, _) => await SaveAsync(s => s with { AllowClipboard = _clipboard.IsOn });
        kvm.Children.Add(Row("Allow KVM to read the clipboard", _clipboard));
    }

    protected override void FillControls(HostSettings settings)
    {
        _interval.Value = settings.IntervalMs;
        for (var i = 0; i < _groups.Length; ++i) _groups[i].IsOn = (settings.Groups & (1u << i)) != 0;
        _clipboard.IsOn = settings.AllowClipboard;
    }
}
