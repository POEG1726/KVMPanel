using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using KVMPanel.Host.Core.Telemetry;

namespace KVMPanel.Host.Tests.Telemetry;

public class SensorDecodeTests
{
    private static Sample Cycle(Action<Sample> fill)
    {
        var sample = new Sample();
        sample.Begin(false);
        fill(sample);
        sample.End();
        return sample;
    }

    private static Dictionary<string, Metric> ById(Sample sample) => sample.Metrics.ToDictionary(m => m.Id);

    [Fact]
    public void NativeLayoutsMatchTheCAbi()
    {
        Assert.Equal(40, Unsafe.SizeOf<Nvml.Field>());
        Assert.Equal(168, Unsafe.SizeOf<NvApi.Thermals>());
        Assert.Equal(68, Unsafe.SizeOf<Nvml.PciInfo>());
        Assert.Equal(24, Unsafe.SizeOf<Nvml.MemoryInfo>());
        Assert.Equal(1572, Unsafe.SizeOf<Radeon.Adapter>());
        Assert.Equal(2052, Unsafe.SizeOf<Radeon.PmLog>());
        Assert.Equal(1352, Unsafe.SizeOf<IpHelper.Row>());
        Assert.Equal(1280, (int)Marshal.OffsetOf<IpHelper.Row>(nameof(IpHelper.Row.OutOctets)));
        Assert.Equal(1192, (int)Marshal.OffsetOf<IpHelper.Row>(nameof(IpHelper.Row.TransmitLinkSpeed)));
        Assert.Equal(1152, (int)Marshal.OffsetOf<IpHelper.Row>(nameof(IpHelper.Row.InterfaceAndOperStatusFlags)));
        Assert.Equal(24, Unsafe.SizeOf<Pdh.Item>());
        Assert.Equal(568, Unsafe.SizeOf<Processes.ProcessEntry>());
        Assert.Equal(96, Unsafe.SizeOf<Processes.MemoryCounters>());
        Assert.Equal(16, Unsafe.SizeOf<Native.GroupAffinity>());
        Assert.Equal(64, Unsafe.SizeOf<Native.MemoryStatus>());
    }

    [Fact]
    public void NvmlFieldValueFollowsTheTag()
    {
        var field = new Nvml.Field { Type = 0, Real = 61.5 };
        Assert.Equal(61.5, Nvml.FieldValue(field));
        field = new Nvml.Field { Type = 1, UInt = 70 };
        Assert.Equal(70, Nvml.FieldValue(field));
        field = new Nvml.Field { Type = 2, ULong = 0xffffffff00000048 };
        Assert.Equal(72, Nvml.FieldValue(field)); // unsigned long is 32-bit on Windows
        field = new Nvml.Field { Type = 3, ULong = 80 };
        Assert.Equal(80, Nvml.FieldValue(field));
        field = new Nvml.Field { Type = 4, SLong = -5 };
        Assert.Equal(-5, Nvml.FieldValue(field));
        field = new Nvml.Field { Type = 5, SInt = 66 };
        Assert.Equal(66, Nvml.FieldValue(field));
        field = new Nvml.Field { Type = 6, SInt = 66 };
        Assert.Equal(-1000, Nvml.FieldValue(field));
    }

    [Fact]
    public void NvmlBusIdFunction()
    {
        Assert.Equal(0u, Nvml.PciFunction("00000000:01:00.0\0junk"u8));
        Assert.Equal(0xau, Nvml.PciFunction("00000000:01:00.a\0"u8));
        Assert.Equal(0u, Nvml.PciFunction("00000000:01:00\0"u8));
        Assert.Equal(3u, Nvml.PciFunction("0000:41:00.3"u8));
    }

    [Fact]
    public void NvApiChannelsAndCelsius()
    {
        Assert.Equal(2, NvApi.MemoryChannel("NVIDIA GeForce RTX 5090", out bool blackwell));
        Assert.True(blackwell);
        Assert.Equal(2, NvApi.MemoryChannel("NVIDIA RTX PRO 6000 Blackwell", out blackwell));
        Assert.True(blackwell);
        Assert.Equal(7, NvApi.MemoryChannel("NVIDIA GeForce RTX 4090", out blackwell));
        Assert.False(blackwell);
        Assert.Equal(9, NvApi.MemoryChannel("NVIDIA GeForce RTX 3080", out _));
        Assert.Null(NvApi.MemoryChannel("NVIDIA GeForce GTX 1080", out _));
        Assert.Equal(50.5, NvApi.Celsius(50 * 256 + 128));
        Assert.Equal(0, NvApi.Celsius(unchecked((int)0xffffff00)));
        Assert.Equal(0, NvApi.Celsius(0));
        Assert.Equal(0, NvApi.Celsius(150 * 256));
    }

    [Fact]
    public void BlackwellHotspotTakesTheHighestValidChannel()
    {
        ulong Valid(double celsius) => (1UL << 30) | (ulong)(celsius * 256);
        Assert.Equal(71.5, Hotspot.Decode([Valid(60), Valid(71.5), 70 * 256, Valid(65), Valid(150), Valid(99)]));
        Assert.Equal(0, Hotspot.Decode([0, 0, 0, 0, 0, Valid(80)]));
    }

    [Fact]
    public void RadeonFieldsFilterAndScale()
    {
        Assert.Equal(0xb8dd9d411f0a3994UL, Radeon.Key(0x13, 0, 0)); // FNV-1a of {0x1002, bus, device, function}
        var sensors = new int[512];
        void Set(int index, int value) { sensors[index * 2] = 1; sensors[index * 2 + 1] = value; }
        Set(1, 600); Set(2, 3000); Set(8, 0); Set(9, 55); Set(19, 3); Set(21, 1334); Set(27, 151); Set(73, 20);
        var sample = Cycle(s => Radeon.Publish(s, Groups.All, "AMD Radeon(TM) Graphics", 7, sensors));
        Assert.Equal(["gpu.0000000000000007.clock", "gpu.0000000000000007.mem_clock", "gpu.0000000000000007.mem_temp",
                      "gpu.0000000000000007.load", "gpu.0000000000000007.core_v", "gpu.0000000000000007.power"],
                     sample.Metrics.Select(m => m.Id));
        Assert.Equal(1.334, ById(sample)["gpu.0000000000000007.core_v"].Value, 9);
        Assert.Equal("AMD Radeon(TM) Graphics", sample.Metrics[0].Label);
        sample = Cycle(s => Radeon.Publish(s, Groups.Gpu, "x", 7, sensors));
        Assert.Equal(3, sample.Count);
    }

    [Fact]
    public void FchBclkCpuidAndPllDecode()
    {
        Assert.True(FchBclk.Supported(0x00B40F40));  // Granite Ridge, family 1Ah model 44h
        Assert.True(FchBclk.Supported(0x00A60F12));  // Raphael, family 19h model 61h
        Assert.True(FchBclk.Supported(0x00A20F10));  // Vermeer, family 19h model 21h
        Assert.False(FchBclk.Supported(0x00A50F00)); // Cezanne, family 19h model 50h
        Assert.False(FchBclk.Supported(0x000906A3)); // Intel family 6
        uint Pll(uint index, uint fraction) => (index << 4) | (fraction << 25);
        Assert.Equal(100.0, FchBclk.Decode(Pll(0, 0)));          // 0 ^ 100
        Assert.Equal(100.25, FchBclk.Decode(Pll(0, 4)));
        Assert.Equal(103.0, FchBclk.Decode(Pll(3, 0)));          // 3 ^ 100 = 103
        Assert.Equal(164 ^ 40, FchBclk.Decode(Pll(40, 0)));      // 140
        Assert.Equal(132.0, FchBclk.Decode(Pll(32, 0)));         // 32 ^ 164
        Assert.Equal(0, FchBclk.Decode(Pll(100, 0)));            // 100 ^ 164 = 192
    }

    [Fact]
    public void DiskInstanceNumber()
    {
        Assert.True(TelemetrySources.TryParseDisk("0 C: D:", out var disk));
        Assert.Equal(0UL, disk);
        Assert.True(TelemetrySources.TryParseDisk("12", out disk));
        Assert.Equal(12UL, disk);
        Assert.False(TelemetrySources.TryParseDisk("_Total", out _));
        Assert.False(TelemetrySources.TryParseDisk("3:", out _));
        Assert.False(TelemetrySources.TryParseDisk("", out _));
    }

    [Fact]
    public void RyzenProfileMatchesWholeBrandWords()
    {
        Assert.Equal(0x620205u, RyzenPm.MatchProfile("AMD Ryzen 9 9950X3D 16-Core Processor            ")!.Version);
        Assert.Equal(0x620105u, RyzenPm.MatchProfile("  AMD Ryzen 7 9800X3D")!.Version);
        Assert.Null(RyzenPm.MatchProfile("AMD Ryzen 9 9950X3D2 16-Core Processor"));
        Assert.Null(RyzenPm.MatchProfile("AMD Ryzen 9 9950X 16-Core Processor"));
        Assert.Null(RyzenPm.MatchProfile(null));
    }

    [Fact]
    public void RyzenUnpacksTwoFloatsPerCell()
    {
        var floats = new float[] { 1.5f, -2.25f, 100f, 0.875f };
        var cells = MemoryMarshal.Cast<float, ulong>(floats).ToArray();
        var values = new float[4];
        RyzenPm.Unpack(cells, values);
        Assert.Equal(floats, values);
        Assert.Equal(46.0, RyzenPm.Ratio(920, granite: true)); // 0x398 / 20
        Assert.Equal(36.0, RyzenPm.Ratio((8UL << 8) | 144, granite: false));
        Assert.Equal(0, RyzenPm.Ratio(144, granite: false));
    }

    [Fact]
    public void RyzenGraniteRidgeTableIdsAndScaling()
    {
        var profile = RyzenPm.Profiles[1]; // 9950X3D
        var v = new float[RyzenPm.TableFloats];
        v[2] = 200; v[3] = 150; v[8] = 160; v[9] = 40; v[10] = 95; v[63] = 225;
        v[11] = 72.5f; v[49] = 1.25f; v[50] = 30; v[55] = 12; v[60] = 600; v[58] = 1.1f;
        v[profile.Fclk] = 2100; v[profile.Uclk] = 3000; v[profile.Mclk] = 3000; v[profile.SocV] = 1.2f;
        v[profile.DramRead] = 12.5f; v[profile.DramWrite] = 250;
        v[profile.CoreTemp] = 65; v[profile.CoreTemp + 1] = 116;
        v[profile.CoreVoltage] = 1.1f; v[profile.CorePower] = 8;
        var sample = Cycle(s => RyzenPm.Publish(s, Groups.All, profile, v, true, [46.0, 0]));
        var m = ById(sample);
        const string key = "185b9e7ee6ebb2ce"; // FNV-1a of the brand, as in the C probe on this PC
        Assert.Equal(12.5e9, m[$"mem.{key}.dram_read"].Value);
        Assert.True(double.IsNaN(m[$"mem.{key}.dram_write"].Value)); // above 200 GB/s
        Assert.Equal("", m[$"mem.{key}.dram_read"].Label);
        Assert.Equal(72.5, m["cpu.tctl"].Value);
        Assert.Equal(2100, m["cpu.fclk"].Value);
        Assert.Equal("CPU SoC", m[$"cpu.{key}.soc_v"].Label);
        Assert.Equal(46.0, m["cpu.585b9e7ee6ebb2ce.ratio"].Value);
        Assert.Equal("Windows core 0", m["cpu.585b9e7ee6ebb2ce.ratio"].Label);
        Assert.True(double.IsNaN(m["cpu.585b9e7ee6ebb2cf.ratio"].Value));
        Assert.Equal(150, m["cpu.ppt"].Value);
        Assert.Equal(75, m[$"cpu.{key}.ppt_pct"].Value);
        Assert.Equal(25, m[$"cpu.{key}.tdc_pct"].Value);
        Assert.Equal(95, m[$"cpu.{key}.thermal_limit"].Value);
        Assert.Equal(1.1f, m[$"cpu.{key}.misc_v"].Value);
        Assert.Equal(30, m[$"cpu.{key}.core_a"].Value);
        Assert.Equal(12, m[$"cpu.{key}.soc_a"].Value);
        Assert.True(double.IsNaN(m[$"cpu.{key}.misc_a"].Value)); // 600 A rejected
        Assert.Equal(1.25f, m["cpu.vcore"].Value);
        Assert.Equal(65, m["cpu.985b9e7ee6ebb2ce.tctl"].Value);
        Assert.Equal("CPU core 0", m["cpu.985b9e7ee6ebb2ce.tctl"].Label);
        Assert.True(double.IsNaN(m["cpu.985b9e7ee6ebb2cf.tctl"].Value)); // 116 °C rejected
        Assert.Equal(8, m["cpu.985b9e7ee6ebb2ce.core_power"].Value);
        Assert.Equal(70, sample.Count);
    }

    [Fact]
    public void RyzenWithoutTableMatchesTheCProbeOrder()
    {
        // The C probe on this PC without PawnIO access: all ids present with null values, in this order.
        var sample = Cycle(s => RyzenPm.Publish(s, Groups.All, RyzenPm.Profiles[1], new float[RyzenPm.TableFloats], false,
                                                new double[2]));
        var ids = sample.Metrics.Select(m => m.Id).ToArray();
        Assert.Equal(["mem.185b9e7ee6ebb2ce.dram_read", "mem.185b9e7ee6ebb2ce.dram_write", "cpu.tctl", "cpu.fclk",
                      "mem.uclk", "mem.mclk", "cpu.185b9e7ee6ebb2ce.soc_v", "cpu.585b9e7ee6ebb2ce.ratio",
                      "cpu.585b9e7ee6ebb2cf.ratio", "cpu.ppt"], ids[..10]);
        Assert.Equal("cpu.985b9e7ee6ebb2c1.core_power", ids[^1]);
        Assert.All(sample.Metrics, m => Assert.True(double.IsNaN(m.Value)));
    }

    [Fact]
    public void RyzenVermeerPublishesPackagePowerOnly()
    {
        var profile = RyzenPm.Profiles[2]; // 5600X
        var v = new float[RyzenPm.TableFloats];
        v[1] = 76; v[11] = 50;
        var sample = Cycle(s => RyzenPm.Publish(s, Groups.Cpu, profile, v, true, []));
        var key = Sample.Identity(Encoding.ASCII.GetBytes(profile.Brand));
        Assert.Equal([$"cpu.{key:x16}.package_power"], sample.Metrics.Select(m => m.Id));
        Assert.Equal(76, sample.Metrics[0].Value);
    }
}
