using KVMPanel.Host.Core.Telemetry;

namespace KVMPanel.Host.Tests;

public class SampleTests
{
    [Fact]
    public void FirstFiniteValueWinsAndIsCounted()
    {
        var sample = new Sample();
        sample.Begin(true);
        sample.Put("cpu.load", "CPU load", double.NaN);
        sample.Put("cpu.load", null, 12.5);
        sample.Put("cpu.load", null, 99);
        Assert.Equal(1, sample.Count);
        Assert.Equal(12.5, sample.Metrics[0].Value);
        Assert.Equal("CPU load", sample.Metrics[0].Label);
        Assert.Equal(1u, sample.Available);
    }

    [Fact]
    public void JunctionAndHotspotCounters()
    {
        var sample = new Sample();
        sample.Begin(true);
        sample.Put("gpu.mem_junction", null, 80);
        sample.Put("gpu.0123456789abcdef.mem_junction", null, 81);
        sample.Put("gpu.0123456789abcdef.hotspot", null, 70);
        Assert.Equal(1u, sample.Junctions);
        Assert.Equal(1u, sample.Hotspots);
    }

    [Fact]
    public void DeviceIdsAreRetiredAfterTwoMissedScans()
    {
        var sample = new Sample();
        sample.Begin(true);
        sample.DeviceMetric("net", 0xabcUL, "rx", "Ethernet", 1);
        sample.DeviceScan = Groups.Network;
        sample.End();
        Assert.Equal("net.0000000000000abc.rx", sample.Metrics[0].Id);
        sample.Begin(false);
        sample.DeviceScan = Groups.Network;
        sample.End();
        Assert.Equal(1, sample.Count);
        sample.Begin(false);
        sample.DeviceScan = Groups.Network;
        sample.End();
        Assert.Equal(0, sample.Count);
    }

    [Fact]
    public void LongLabelsAndIdsAreCutLikeTheCCollector()
    {
        var sample = new Sample();
        sample.Begin(true);
        sample.DeviceMetric("disk", 1, "temperature", new string('x', 40), 30);
        Assert.Equal(33, sample.Metrics[0].Label.Length);
        sample.Put(new string('a', 48), null, 1);
        Assert.Equal(1, sample.Count);
        Assert.Equal("中中", Sample.TruncateUtf8("中中中", 7));
    }

    [Fact]
    public void IdentityIsFnv1a64() =>
        Assert.Equal(0xaf63dc4c8601ec8cUL, Sample.Identity("a"u8));
}
