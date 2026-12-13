// Short part names for the Dashboard's hardware line.

using KVMPanel.Host.Core.Services;

namespace KVMPanel.Host.Tests.Services;

public class HardwareInfoTests
{
    [Theory]
    [InlineData("AMD Ryzen 9 9950X3D 16-Core Processor", "Ryzen 9 9950X3D")]
    [InlineData("Intel(R) Core(TM) i9-14900K", "Core i9-14900K")]
    [InlineData("13th Gen Intel(R) Core(TM) i7-13700K", "Core i7-13700K")]
    [InlineData("AMD Ryzen 7 8845HS w/ Radeon 780M Graphics", "Ryzen 7 8845HS")]
    [InlineData("Intel(R) Core(TM) i7-8700 CPU @ 3.20GHz", "Core i7-8700")]
    public void CpuNames(string raw, string name) => Assert.Equal(name, HardwareInfo.CpuName(raw));

    [Theory]
    [InlineData("NVIDIA GeForce RTX 5090", "RTX 5090")]
    [InlineData("AMD Radeon RX 9070 XT", "RX 9070 XT")]
    [InlineData("AMD Radeon(TM) Graphics", "Radeon")]
    [InlineData("Intel(R) Arc(TM) B580 Graphics", "Arc B580")]
    public void GpuNames(string raw, string name) => Assert.Equal(name, HardwareInfo.GpuName(raw));

    [Theory]
    [InlineData("MAG X870 TOMAHAWK WIFI (MS-7E51)", "MAG X870 TOMAHAWK WIFI")]
    [InlineData("B850M AORUS ELITE ICE", "B850M AORUS ELITE ICE")]
    [InlineData("To be filled by O.E.M.", null)]
    public void BoardNames(string raw, string? name) => Assert.Equal(name, HardwareInfo.BoardName(raw));

    [Theory]
    [InlineData("Samsung", "SSD 990 EVO Plus 4TB", 4_000_787_030_016L, "990 EVO Plus 4T")]
    [InlineData(null, "Samsung SSD 990 PRO 2TB", 2_000_398_934_016L, "990 PRO 2T")]
    [InlineData(null, "WD_BLACK SN850X 2000GB", 2_000_398_934_016L, "WD_BLACK SN850X 2T")]
    [InlineData(null, "SAMSUNG MZVL21T0HCLR-00B00", 1_024_209_543_168L, "SSD 1T")]
    [InlineData(null, "KINGSTON SNV2S500G", 500_107_862_016L, "SNV2S500G 500G")]
    [InlineData("", "", 512_110_190_592L, "SSD 512G")]
    public void DiskNames(string? vendor, string product, long bytes, string name) =>
        Assert.Equal(name, HardwareInfo.DiskName(vendor, product, bytes));

    [Fact]
    public void DiskNamesFitTheField() =>
        Assert.True(HardwareInfo.DiskName(null, new string('x', 80) + " Drive", 1_000_000_000_000L)!.Length <= HardwareInfo.DiskNameMax);

    [Fact]
    public void InternalBusesOnly()
    {
        Assert.True(HardwareInfo.InternalBus(17)); // NVMe
        Assert.True(HardwareInfo.InternalBus(11)); // SATA
        Assert.False(HardwareInfo.InternalBus(7)); // USB
        Assert.False(HardwareInfo.InternalBus(14)); // virtual
    }

    private static byte[] Type17(ushort size, byte type, ushort speed, ushort configured, uint extended = 0)
    {
        var s = new byte[0x22];
        s[0] = 17;
        s[1] = 0x22;
        BitConverter.GetBytes(size).CopyTo(s, 0x0C);
        s[0x12] = type;
        BitConverter.GetBytes(speed).CopyTo(s, 0x15);
        BitConverter.GetBytes(extended).CopyTo(s, 0x1C);
        BitConverter.GetBytes(configured).CopyTo(s, 0x20);
        return [.. s, (byte)'A', 0, 0];
    }

    [Fact]
    public void MemoryFromSmbios()
    {
        byte[] other = [4, 4, 0, 0, 0, 0];
        byte[] empty = Type17(0, 0x22, 0, 0);
        byte[] end = [127, 4, 0, 0, 0, 0];
        var table = other.Concat(Type17(0x7FFF, 0x22, 4800, 6000, 32768)).Concat(empty)
                         .Concat(Type17(0x7FFF, 0x22, 4800, 6000, 32768)).Concat(end).ToArray();
        var modules = HardwareInfo.MemoryModules(table);
        Assert.Equal(2, modules.Count);
        Assert.Equal("DDR5-6000 2×32G", HardwareInfo.MemoryName(modules));
        Assert.Equal("DDR4-3200 48G", HardwareInfo.MemoryName(
            [new(32768, 0x1A, 3200), new(16384, 0x1A, 3600)]));
        Assert.Null(HardwareInfo.MemoryName([]));
    }

    [Fact]
    public void SnapshotHasEveryField()
    {
        var hardware = HardwareInfo.Build(null, "RTX 5090", null, null, Enumerable.Range(0, 10).Select(i => $"SSD {i}T"));
        Assert.Null(hardware["cpu"]);
        Assert.Equal("RTX 5090", (string?)hardware["gpu"]);
        Assert.Equal(8, hardware["disks"]!.AsArray().Count);
        Assert.Equal(5, hardware.Count);
    }
}
