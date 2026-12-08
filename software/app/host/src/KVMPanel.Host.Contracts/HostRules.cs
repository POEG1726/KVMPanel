namespace KVMPanel.Host.Contracts;

/// <summary>Rules the window applies before it sends settings; ported from pc-telemetry main.c.</summary>
public static class HostRules
{
    /// <summary>
    /// The command line for a picked Basalt start script, as the old settings window's 浏览 button built it:
    /// PowerShell 7 for .ps1 (basalt-ctl.ps1 gets " start"), cmd for .cmd/.bat, the quoted path otherwise.
    /// </summary>
    public static string StartCommandFor(string path)
    {
        var extension = Path.GetExtension(path);
        if (extension.Equals(".ps1", StringComparison.OrdinalIgnoreCase))
            return $"pwsh -NoProfile -ExecutionPolicy Bypass -File \"{path}\"" +
                   (Path.GetFileName(path).Equals("basalt-ctl.ps1", StringComparison.OrdinalIgnoreCase) ? " start" : "");
        if (extension.Equals(".cmd", StringComparison.OrdinalIgnoreCase) || extension.Equals(".bat", StringComparison.OrdinalIgnoreCase))
            return $"cmd /c \"{path}\"";
        return $"\"{path}\"";
    }

    /// <summary>The 8 collection groups in bit order, with the old window's labels.</summary>
    public static readonly string[] GroupNames =
    [
        "CPU 负载与基本传感器", "内存与 DIMM 温度", "显卡基本指标", "显存结温（Memory Junction）", "每张网络适配器",
        "磁盘温度与读写", "超频读数（驱动支持的电压、时钟和功耗限制）", "GPU 核心热点（Core Junction / Hot Spot）",
    ];
}
