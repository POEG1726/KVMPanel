// Board settings choices; port of the tables at the top of pc-telemetry companion_ui.c.

namespace KVMPanel.Host.Contracts.Board;

/// <summary>Board config values in combo order, with the old settings window's labels.</summary>
public static class BoardChoices
{
    public static readonly string[] Orientations = ["normal", "right", "inverted", "left"];
    public static readonly string[] OrientationLabels = ["Normal", "Rotate right 90°", "Upside down 180°", "Rotate left 90°"];
    public static readonly string[] Actions = ["none", "toggle_settings", "toggle_screen", "cycle_brightness", "pause_kvm", "stop_mcp"];
    public static readonly string[] ActionLabels = ["None", "Toggle settings", "Screen on/off", "Cycle brightness", "Pause remote KVM", "Stop MCP"];
    public static readonly string[] Languages = ["en", "zh"];
    public static readonly string[] LanguageLabels = ["English", "Simplified Chinese"];
    public static readonly string[] Pages = ["home", "ai", "apps", "media"];
    public static readonly string[] PageLabels = ["Home", "AI usage", "Applications", "Media"];
    public static readonly string[] NetModes = ["ncm", "rndis"];
    public static readonly string[] NetModeLabels = ["NCM", "RNDIS"];
    public static readonly string[] Layouts = ["key4", "key3_ref"];
    public static readonly string[] LayoutLabels = ["4 Key mics", "3 Key mics + reference mic"];
    public static readonly string[] Postfilters = ["wiener", "gtcrn"];
    public static readonly string[] PostfilterLabels = ["Wiener (default)", "GTCRN neural network"];

    /// <summary>The 9 USB functions in config field order.</summary>
    public static readonly (string Key, string Name)[] UsbOptions =
    [
        ("keyboard", "Keyboard"), ("mouse_rel", "Relative mouse"), ("mouse_abs", "Absolute mouse"),
        ("mouse_merge", "Merged mouse"), ("storage", "Virtual media"), ("net", "USB network"),
        ("acm", "USB serial"), ("telemetry", "Telemetry"), ("microphone", "USB microphone"),
    ];

    /// <summary>Index of <paramref name="value"/> in <paramref name="choices"/>, or -1 (set_choice leaves the combo unchanged).</summary>
    public static int IndexOf(IReadOnlyList<string> choices, string? value)
    {
        for (var i = 0; value is not null && i < choices.Count; ++i)
            if (choices[i] == value) return i;
        return -1;
    }

    /// <summary>The choice at a combo index, the first one when out of range (choice() in C).</summary>
    public static string At(IReadOnlyList<string> choices, int index) =>
        index >= 0 && index < choices.Count ? choices[index] : choices[0];
}
