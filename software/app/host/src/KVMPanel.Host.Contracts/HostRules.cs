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
        "CPU load and basic sensors", "Memory and DIMM temperature", "GPU basic metrics", "GPU memory junction", "Each network adapter",
        "Disk temperature and I/O", "Overclocking readings (voltages, clocks and power limits the drivers expose)", "GPU core hotspot (Core Junction / Hot Spot)",
    ];
}
