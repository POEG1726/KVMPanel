using KVMPanel.Host.Core.Telemetry;

namespace KVMPanel.Host.Tests.Telemetry;

public class Ddr5Tests
{
    /// <summary>A simulated SMBus with SPD5118 hubs and JEDEC PMICs; it never touches hardware.</summary>
    private sealed class FakeSmbus : IPawnExecutor
    {
        public readonly Dictionary<(uint Address, uint Register), ulong> Registers = [];
        public readonly Dictionary<uint, Dictionary<int, ulong>> Adc = [];
        public readonly List<(uint Address, ulong Value)> SelectorWrites = [];
        public bool FailSelectorAfterFirstWrite;

        public bool Read(string operation, ReadOnlySpan<ulong> input, Span<ulong> output)
        {
            Assert.Equal("ioctl_smbus_xfer", operation);
            uint address = (uint)input[0], register = (uint)input[2];
            if (input[1] == 0)
            {
                // Byte write: only the PMIC ADC selector (R30) may be written.
                Assert.Equal(5, input.Length);
                Assert.Equal(0x30u, register);
                Assert.Equal(2UL, input[3]);
                Assert.Equal(0, output.Length);
                if (FailSelectorAfterFirstWrite && SelectorWrites.Count > 0)
                    return false;
                SelectorWrites.Add((address, input[4]));
                Registers[(address, 0x30)] = input[4];
                return true;
            }
            Assert.Equal(1, output.Length);
            if (register == 0x31 && Adc.TryGetValue(address, out var channels) &&
                Registers.TryGetValue((address, 0x30), out var selector))
            {
                output[0] = channels.GetValueOrDefault((int)((selector >> 3) & 0xf), 0UL);
                return true;
            }
            if (!Registers.TryGetValue((address, register), out var value))
                return false;
            output[0] = value;
            return true;
        }
    }

    private static FakeSmbus OneDimm()
    {
        var bus = new FakeSmbus();
        // SPD hub at 0x51 (slot 1): SPD5118 id, temperature sensor present and enabled, 45.25 °C.
        bus.Registers[(0x51, 0)] = 0x1851;
        bus.Registers[(0x51, 5)] = 2;
        bus.Registers[(0x51, 0x1a)] = 0;
        bus.Registers[(0x51, 0x31)] = 181 << 2;
        // Its PMIC at 0x49: Richtek-style vendor id, enabled, input over-temperature warning and an OV flag.
        bus.Registers[(0x49, 0x3c)] = 0x850d;
        bus.Registers[(0x49, 0x32)] = 0x80;
        bus.Registers[(0x49, 0x08)] = 0x40;
        bus.Registers[(0x49, 0x09)] = 0;
        bus.Registers[(0x49, 0x0a)] = 0x10;
        bus.Registers[(0x49, 0x0b)] = 0;
        bus.Registers[(0x49, 0x30)] = 0x80;
        bus.Registers[(0x49, 0x1b)] = 0x40;
        bus.Registers[(0x49, 0x1a)] = 2;
        bus.Registers[(0x49, 0x0c)] = 40;
        bus.Adc[0x49] = new() { [0] = 73, [2] = 74, [3] = 75, [5] = 72, [8] = 120, [9] = 67 };
        return bus;
    }

    private static Sample Read(Ddr5 ddr5, bool probe)
    {
        var sample = new Sample();
        sample.Begin(false);
        ddr5.Read(sample, probe);
        sample.End();
        return sample;
    }

    [Theory]
    [InlineData(181 << 2, 45.25)]
    [InlineData((0x800 - 42) << 2, -10.5)]
    [InlineData(500 << 2, 125.0)]
    [InlineData((0x800 - 160) << 2, -40.0)]
    [InlineData((181 << 2) | 0xe003, 45.25)] // reserved bits are ignored
    public void SpdHubTemperature(int raw, double celsius) => Assert.Equal(celsius, Ddr5.DecodeTemperature((ulong)raw));

    [Theory]
    [InlineData(501 << 2)]
    [InlineData((0x800 - 161) << 2)]
    public void SpdHubTemperatureOutOfRange(int raw) => Assert.Null(Ddr5.DecodeTemperature((ulong)raw));

    [Fact]
    public void ProbeReadsEveryRailAndRestoresTheAdcSelector()
    {
        var bus = OneDimm();
        var sample = Read(new Ddr5(bus, 0), probe: true);
        var rows = sample.Metrics.Select(m => (m.Id, m.Label, Math.Round(m.Value, 6))).ToArray();
        Assert.Equal(
        [
            ("mem.dimm.51", "", 45.25),
            ("dimm.0000000000000051.pmic_hot", "DIMM 0x51", 1),
            ("dimm.0000000000000051.pmic_ov", "DIMM 0x51", 1),
            ("dimm.0000000000000051.pmic_uv", "DIMM 0x51", 0),
            ("dimm.0000000000000051.power", "DIMM 0x51", 5),
            ("dimm.0000000000000051.swa_v", "DIMM 0x51", 1.095),
            ("dimm.0000000000000051.swb_v", "DIMM 0x51", 1.11),
            ("dimm.0000000000000051.swc_v", "DIMM 0x51", 1.125),
            ("dimm.0000000000000051.vin_v", "DIMM 0x51", 5.04),
            ("dimm.0000000000000051.ldo18_v", "DIMM 0x51", 1.8),
            ("dimm.0000000000000051.ldo10_v", "DIMM 0x51", 1.005),
        ], rows);
        // Channel 0 is already selected; every other rail is selected and then restored to the original 0x80.
        Assert.Equal([(0x49u, 0x90UL), (0x49u, 0x80UL), (0x49u, 0x98UL), (0x49u, 0x80UL), (0x49u, 0xa8UL), (0x49u, 0x80UL),
                      (0x49u, 0xc0UL), (0x49u, 0x80UL), (0x49u, 0xc8UL), (0x49u, 0x80UL)], bus.SelectorWrites);
        Assert.Equal(0x80UL, bus.Registers[(0x49, 0x30)]);
    }

    [Fact]
    public void FailedRestoreDisablesTheAdcForThatDimm()
    {
        var bus = OneDimm();
        bus.FailSelectorAfterFirstWrite = true;
        var sample = Read(new Ddr5(bus, 0), probe: true);
        Assert.DoesNotContain(sample.Metrics, m => m.Id.EndsWith("_v", StringComparison.Ordinal));
        Assert.Contains(sample.Metrics, m => m.Id == "dimm.0000000000000051.power");
        Assert.Single(bus.SelectorWrites); // later rails skip the unsupported ADC
    }

    [Fact]
    public void DisabledTemperatureSensorReportsNull()
    {
        var bus = OneDimm();
        bus.Registers[(0x51, 0x1a)] = 1; // sensor disabled
        bus.Registers.Remove((0x49, 0x3c)); // no PMIC answer
        var sample = Read(new Ddr5(bus, 0), probe: false);
        Assert.Equal(["mem.dimm.51"], sample.Metrics.Select(m => m.Id));
        Assert.True(double.IsNaN(sample.Metrics[0].Value));
    }

    private static byte[] Smbios(params byte[][] structures)
    {
        var table = new List<byte>(new byte[8]);
        foreach (var structure in structures)
        {
            table.AddRange(structure);
            table.AddRange(new byte[] { 0, 0 });
        }
        table.AddRange(new byte[] { 127, 4, 0, 0, 0, 0 });
        return [.. table];
    }

    private static byte[] MemoryDevice(byte type, ushort size)
    {
        var entry = new byte[0x28];
        entry[0] = 17;
        entry[1] = 0x28;
        entry[0x0c] = (byte)size;
        entry[0x0d] = (byte)(size >> 8);
        entry[0x12] = type;
        return entry;
    }

    [Fact]
    public void SmbiosDdr5Detection()
    {
        byte[] bios = [0, 0x18, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20];
        Assert.True(Ddr5.HasDdr5(Smbios(bios, MemoryDevice(0x22, 0), MemoryDevice(0x22, 0x8000))));
        Assert.False(Ddr5.HasDdr5(Smbios(bios, MemoryDevice(0x22, 0))));
        Assert.False(Ddr5.HasDdr5(Smbios(MemoryDevice(0x1a, 0x4000))));
        Assert.False(Ddr5.HasDdr5(new byte[8]));
    }
}
