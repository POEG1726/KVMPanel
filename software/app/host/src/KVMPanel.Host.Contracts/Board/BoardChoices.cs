// Board settings choices; port of the tables at the top of pc-telemetry companion_ui.c.

namespace KVMPanel.Host.Contracts.Board;

/// <summary>Board config values in combo order, with the old settings window's labels.</summary>
public static class BoardChoices
{
    public static readonly string[] Orientations = ["normal", "right", "inverted", "left"];
    public static readonly string[] OrientationLabels = ["正常", "右转 90°", "倒转 180°", "左转 90°"];
    public static readonly string[] Actions = ["none", "toggle_settings", "toggle_screen", "cycle_brightness", "pause_kvm", "stop_mcp"];
    public static readonly string[] ActionLabels = ["无操作", "切换设置", "开关屏幕", "切换亮度", "暂停远程 KVM", "停止 MCP"];
    public static readonly string[] Languages = ["en", "zh"];
    public static readonly string[] LanguageLabels = ["English", "简体中文"];
    public static readonly string[] Pages = ["home", "ai", "apps", "media"];
    public static readonly string[] PageLabels = ["主页", "AI 用量", "应用资源", "媒体"];
    public static readonly string[] NetModes = ["ncm", "rndis"];
    public static readonly string[] NetModeLabels = ["NCM", "RNDIS"];
    public static readonly string[] Layouts = ["key4", "key3_ref"];
    public static readonly string[] LayoutLabels = ["4 颗 Key 麦", "3 颗 Key 麦 + 参考麦"];
    public static readonly string[] Postfilters = ["wiener", "gtcrn"];
    public static readonly string[] PostfilterLabels = ["Wiener（默认）", "GTCRN 神经网络"];

    /// <summary>The 9 USB functions in config field order.</summary>
    public static readonly (string Key, string Name)[] UsbOptions =
    [
        ("keyboard", "键盘"), ("mouse_rel", "相对鼠标"), ("mouse_abs", "绝对鼠标"),
        ("mouse_merge", "合并鼠标"), ("storage", "虚拟介质"), ("net", "USB 网络"),
        ("acm", "USB 串口"), ("telemetry", "遥测采集"), ("microphone", "USB 麦克风"),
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
