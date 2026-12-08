// Port of pc-telemetry ddr5.c: DDR5 SPD hub temperatures and PMIC status through a supported SMBus controller.

using System.Runtime.Intrinsics.X86;

namespace KVMPanel.Host.Core.Telemetry;

internal sealed class Ddr5 : IDisposable
{
    private const uint SmbiosProvider = 0x52534d42;
    private const byte SmbiosDdr5 = 0x22;
    internal const int SpdFirst = 0x50, SpdSlots = 8;

    internal static readonly (int Channel, string Id, double VoltsPerLsb)[] Rails =
    [
        (0, "swa_v", 0.015), (2, "swb_v", 0.015), (3, "swc_v", 0.015),
        (5, "vin_v", 0.070), (8, "ldo18_v", 0.015), (9, "ldo10_v", 0.015),
    ];

    private readonly IPawnExecutor bus;
    private nint mutex;
    private uint hubs, temperatureSensors, active, pmicActive, pmicHot, pmicOv, pmicUv, adcUnsupported;
    private int railIndex;
    private readonly byte[] pmicPower = new byte[SpdSlots];
    private readonly byte[,] pmicAdc = new byte[SpdSlots, Rails.Length];
    private bool scanned;
    private long nextSample;
    private readonly double[] temperatures = new double[SpdSlots];

    /// <summary>A zero <paramref name="mutex"/> skips the SMBus lock (simulated buses in tests only).</summary>
    internal Ddr5(IPawnExecutor bus, nint mutex)
    {
        this.bus = bus;
        this.mutex = mutex;
    }

    /// <summary>Probe only machines whose SMBIOS reports an installed DDR5 module.</summary>
    private static unsafe bool InstalledDdr5()
    {
        uint bytes = Native.GetSystemFirmwareTable(SmbiosProvider, 0, null, 0);
        if (bytes < 8 || bytes > 1024 * 1024)
            return false;
        var table = new byte[bytes];
        fixed (byte* data = table)
        {
            if (Native.GetSystemFirmwareTable(SmbiosProvider, 0, data, bytes) != bytes)
                return false;
        }
        return HasDdr5(table);
    }

    /// <summary>Walk the raw SMBIOS table (after its 8-byte header) for a populated type 17 DDR5 device.</summary>
    internal static bool HasDdr5(ReadOnlySpan<byte> table)
    {
        int end = table.Length;
        for (int entry = 8; end - entry >= 4;)
        {
            if (table[entry + 1] < 4 || end - entry < table[entry + 1] || table[entry] == 127)
                break;
            if (table[entry] == 17 && table[entry + 1] > 0x12 && table[entry + 0x12] == SmbiosDdr5 &&
                (table[entry + 0x0c] != 0 || table[entry + 0x0d] != 0))
                return true;
            entry += table[entry + 1];
            while (end - entry >= 2 && (table[entry] != 0 || table[entry + 1] != 0))
                ++entry;
            if (end - entry < 2)
                break;
            entry += 2;
        }
        return false;
    }

    /// <summary>Load the SMBus provider for the CPU vendor's supported controller.</summary>
    public static Ddr5? Open()
    {
        if (!X86Base.IsSupported)
            return null;
        uint vendor = (uint)X86Base.CpuId(0, 0).Ebx;
        string? filename = vendor == 0x68747541 ? "SmbusPIIX4.bin" : vendor == 0x756e6547 ? "SmbusI801.bin" : null;
        if (filename == null || !InstalledDdr5())
            return null;
        var module = PawnModule.Open(filename, out _);
        if (module == null)
            return null;
        var mutex = Native.CreateMutex(0, false, @"Global\Access_SMBUS.HTP.Method");
        if (mutex != 0)
            return new Ddr5(module, mutex);
        module.Dispose();
        return null;
    }

    /// <summary>SPD5118 exposes its identity and temperature through SMBus byte/word reads.</summary>
    private bool ReadRegister(uint address, uint register, bool word, out ulong result)
    {
        Span<ulong> output = stackalloc ulong[1];
        bool ok = bus.Read("ioctl_smbus_xfer", [address, 1, register, word ? 3UL : 2UL], output);
        result = output[0];
        return ok;
    }

    /// <summary>Select only the PMIC ADC's telemetry input. The original selection is restored below.</summary>
    private bool SetAdcSelector(uint address, ulong command) =>
        bus.Read("ioctl_smbus_xfer", [address, 0, 0x30, 2, command], []);

    private void AdcSample(uint address, int slot, int index, ulong old)
    {
        ulong command = (old & 0x87) | ((ulong)Rails[index].Channel << 3);
        pmicAdc[slot, index] = 0;
        if ((adcUnsupported & (1u << slot)) != 0)
            return;

        bool selected = command == old;
        if (!selected && SetAdcSelector(address, command))
        {
            // JESD301-2 requires at least 9 ms for R31 after selecting an input.
            Thread.Sleep(10);
            selected = ReadRegister(address, 0x30, false, out var current) && current == command;
        }
        if (selected && ReadRegister(address, 0x31, false, out var raw) && raw < 255)
            pmicAdc[slot, index] = (byte)raw;

        if (command != old)
        {
            if (!(SetAdcSelector(address, old) &&
                  ReadRegister(address, 0x30, false, out var restored) && restored == old))
            {
                SetAdcSelector(address, old);
                adcUnsupported |= 1u << slot;
                for (int rail = 0; rail < Rails.Length; ++rail)
                    pmicAdc[slot, rail] = 0;
            }
        }
    }

    /// <summary>Read the matched DIMM's JEDEC PMIC real-time status registers.</summary>
    private void PmicStatus(int slot, bool probe)
    {
        uint address = 0x48 + (uint)slot;
        uint flag = 1u << slot;
        if (!ReadRegister(address, 0x3c, true, out var vendor) || vendor == 0 || vendor == 0xffff ||
            !ReadRegister(address, 0x32, false, out var enabled) || (enabled & 0x80) == 0 ||
            !ReadRegister(address, 0x08, false, out var input) ||
            !ReadRegister(address, 0x09, false, out var thermal) ||
            !ReadRegister(address, 0x0a, false, out var ov) ||
            !ReadRegister(address, 0x0b, false, out var uv))
            return;
        pmicActive |= flag;
        if ((thermal & 0x80) != 0 || (input & 0x40) != 0)
            pmicHot |= flag;
        if ((ov & 0xf0) != 0 || (input & 0x01) != 0)
            pmicOv |= flag;
        if ((uv & 0x0f) != 0)
            pmicUv |= flag;

        if (!ReadRegister(address, 0x30, false, out var adc) || (adc & 0x80) == 0)
        {
            for (int rail = 0; rail < Rails.Length; ++rail)
                pmicAdc[slot, rail] = 0;
            return;
        }
        if (ReadRegister(address, 0x1b, false, out var measurementMode) && (measurementMode & 0x40) != 0 &&
            ReadRegister(address, 0x1a, false, out var reportMode) && (reportMode & 2) != 0 &&
            ReadRegister(address, 0x0c, false, out var raw) && raw < 255)
            pmicPower[slot] = (byte)raw;

        // Validate the ADC mux on PMIC vendor IDs verified with the JEDEC client register map.
        if (vendor == 0x850d || vendor == 0x8c8a)
        {
            if (probe)
            {
                for (int i = 0; i < Rails.Length; ++i)
                    AdcSample(address, slot, i, adc);
            }
            else
            {
                AdcSample(address, slot, railIndex, adc);
            }
        }
    }

    /// <summary>SPD5118 MR49/MR50 temperature: 11-bit two's complement in 0.25 °C steps, null outside -40..125 °C.</summary>
    internal static double? DecodeTemperature(ulong raw)
    {
        int degrees = (int)((raw >> 2) & 0x7ff);
        if ((degrees & 0x400) != 0)
            degrees -= 0x800;
        return degrees >= -160 && degrees <= 500 ? degrees * 0.25 : null;
    }

    /// <summary>Read the SPD hub without selecting NVM pages or modifying settings.</summary>
    private void Refresh(bool probe)
    {
        long now = Environment.TickCount64;
        if (now < nextSample)
            return;
        nextSample = now + 1000;
        active = 0;
        pmicActive = pmicHot = pmicOv = pmicUv = 0;
        Array.Clear(pmicPower);
        if (mutex != 0)
        {
            uint lockResult = Native.WaitForSingleObject(mutex, 30);
            if (lockResult != Native.WaitObject0 && lockResult != Native.WaitAbandoned)
                return;
        }
        for (int i = 0; i < SpdSlots; ++i)
        {
            uint address = SpdFirst + (uint)i;
            uint flag = 1u << i;
            if (!scanned && ReadRegister(address, 0, true, out var id) && id == 0x1851)
                hubs |= flag;
            if ((hubs & flag) == 0)
                continue;
            PmicStatus(i, probe);
            if (!ReadRegister(address, 5, false, out var capability) || (capability & 2) == 0)
                continue;
            temperatureSensors |= flag;
            if (!ReadRegister(address, 0x1a, false, out var config) || (config & 1) != 0 ||
                !ReadRegister(address, 0x31, true, out var raw))
                continue;
            if (DecodeTemperature(raw) is { } celsius)
            {
                temperatures[i] = celsius;
                active |= flag;
            }
        }
        scanned = true;
        railIndex = (railIndex + 1) % Rails.Length;
        if (mutex != 0)
            Native.ReleaseMutex(mutex);
    }

    /// <summary>Publish temperatures keyed by hub address, without guessing motherboard slot labels.</summary>
    public void Read(Sample sample, bool probe)
    {
        Refresh(probe);
        for (int i = 0; i < SpdSlots; ++i)
        {
            uint flag = 1u << i;
            if ((temperatureSensors & flag) != 0)
                sample.Put($"mem.dimm.{SpdFirst + i:x2}", "", (active & flag) != 0 ? temperatures[i] : double.NaN);
            if ((pmicActive & flag) == 0)
                continue;
            var label = $"DIMM 0x{SpdFirst + i:X2}";
            ulong key = (ulong)(SpdFirst + i);
            sample.DeviceMetric("dimm", key, "pmic_hot", label, (pmicHot & flag) != 0 ? 1 : 0);
            sample.DeviceMetric("dimm", key, "pmic_ov", label, (pmicOv & flag) != 0 ? 1 : 0);
            sample.DeviceMetric("dimm", key, "pmic_uv", label, (pmicUv & flag) != 0 ? 1 : 0);
            if (pmicPower[i] != 0)
                sample.DeviceMetric("dimm", key, "power", label, pmicPower[i] * 0.125);
            for (int rail = 0; rail < Rails.Length; ++rail)
            {
                double volts = pmicAdc[i, rail] * Rails[rail].VoltsPerLsb;
                if (volts > 0)
                    sample.DeviceMetric("dimm", key, Rails[rail].Id, label, volts);
            }
        }
    }

    public void Dispose()
    {
        (bus as IDisposable)?.Dispose();
        if (mutex != 0)
            Native.CloseHandle(mutex);
        mutex = 0;
    }
}
