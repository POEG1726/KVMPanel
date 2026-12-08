// Port of HostBclk in pc-telemetry host_agent.h: the BCLK status the host agent reports to the board.

namespace KVMPanel.Host.Core.Usb;

/// <summary>State is null when BCLK control is not compiled or has no status yet.</summary>
public sealed record HostBclk(string? State, ulong AgeMs, uint SitimeKhz, uint FchKhz, uint ChipId,
                              bool CmosValid, bool Eclk1, bool Armed, bool Automatic, bool Monitoring, bool Busy)
{
    public static readonly HostBclk None = new(null, 0, 0, 0, 0, false, false, false, false, false, false);
}
