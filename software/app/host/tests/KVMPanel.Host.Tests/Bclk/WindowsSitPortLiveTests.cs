using KVMPanel.Host.Core.Bclk;
using Xunit.Abstractions;

namespace KVMPanel.Host.Tests.Bclk;

/// <summary>Read-only check against this PC's cached SMBIOS table; runs only with KVMPANEL_LIVE=1.</summary>
public sealed class WindowsSitPortLiveTests(ITestOutputHelper output)
{
    [Fact]
    public void BoardReadsCachedSmbios()
    {
        if (Environment.GetEnvironmentVariable("KVMPANEL_LIVE") != "1")
        {
            output.WriteLine("KVMPANEL_LIVE is not 1; the live board check did not run.");
            return;
        }
        // sit_windows_board only calls GetSystemFirmwareTable('RSMB'); nothing is opened or written.
        bool supported = WindowsSitPort.Board();
        output.WriteLine($"WindowsSitPort.Board() = {supported}");
        var expected = Environment.GetEnvironmentVariable("KVMPANEL_LIVE_BOARD");
        if (expected is "0" or "1")
            Assert.Equal(expected == "1", supported);
    }
}
