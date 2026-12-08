// Port of pc-telemetry ryzen.c: hardware telemetry from a recognized Ryzen PM table.

using System.Runtime.InteropServices;
using System.Text;

namespace KVMPanel.Host.Core.Telemetry;

internal sealed record RyzenProfile(string Brand, uint Version, int Floats, int Cores,
                                    int Fclk, int Uclk, int Mclk, int SocV,
                                    int CorePower, int CoreVoltage, int CoreTemp,
                                    int DramRead, int DramWrite);

internal sealed unsafe class RyzenPm : IDisposable
{
    internal const int TableFloats = 614;

    internal static readonly RyzenProfile[] Profiles =
    [
        new("AMD Ryzen 7 9800X3D", 0x620105, 457, 8, 71, 75, 79, 83, 333, 309, 317, 96, 97),
        new("AMD Ryzen 9 9950X3D", 0x620205, 613, 16, 71, 75, 79, 83, 301, 317, 333, 96, 97),
        new("AMD Ryzen 5 5600X", 0x380905, 372, 6, 48, 50, 51, 45, 0, 0, 0, 68, 69),
    ];

    private PawnModule? smu, msr;
    private nint pciMutex;
    private readonly RyzenProfile profile;
    private long nextSample;
    private static readonly float[] Unread = new float[TableFloats];
    private readonly float[] values = new float[TableFloats];
    private bool valid;
    private readonly List<Native.GroupAffinity> affinity = [];
    private readonly double[] ratios = new double[64];

    private RyzenPm(RyzenProfile profile) => this.profile = profile;

    /// <summary>Match the documented map to this exact processor and firmware layout.</summary>
    internal static RyzenProfile? MatchProfile(string? brand)
    {
        if (brand == null)
            return null;
        var name = brand.TrimStart(' ');
        foreach (var profile in Profiles)
        {
            if (name.StartsWith(profile.Brand, StringComparison.Ordinal) &&
                (name.Length == profile.Brand.Length || name[profile.Brand.Length] == ' '))
                return profile;
        }
        return null;
    }

    /// <summary>Identify one logical processor per physical core for local MSR reads.</summary>
    private void CoreAffinities()
    {
        uint bytes = 0;
        Native.GetLogicalProcessorInformationEx(0, null, ref bytes);
        if (bytes == 0 || bytes > 64 * 1024)
            return;
        var data = new byte[bytes];
        fixed (byte* buffer = data)
        {
            if (!Native.GetLogicalProcessorInformationEx(0, buffer, ref bytes))
                return;
            const uint minimum = 32 + 16; // FIELD_OFFSET(Processor.GroupMask) + sizeof(GROUP_AFFINITY)
            for (uint offset = 0; offset < bytes && affinity.Count < 64;)
            {
                byte* entry = buffer + offset;
                int relationship = *(int*)entry;
                uint size = *(uint*)(entry + 4);
                if (size < minimum || size > bytes - offset)
                    break;
                ushort groupCount = *(ushort*)(entry + 30);
                var mask = *(Native.GroupAffinity*)(entry + 32);
                if (relationship == 0 && groupCount != 0 && mask.Mask != 0)
                {
                    mask.Mask &= 0 - mask.Mask;
                    affinity.Add(mask);
                }
                offset += size;
            }
        }
    }

    /// <summary>Resolve the power management table with the driver's shared PCI mutex held.</summary>
    public static RyzenPm? Open(out bool accessDenied)
    {
        accessDenied = false;
        var profile = MatchProfile(Native.CpuBrand());
        if (profile == null)
            return null;
        var ryzen = new RyzenPm(profile);
        ryzen.CoreAffinities();
        ryzen.smu = PawnModule.Open("RyzenSMU.bin", out accessDenied);
        if (ryzen.smu != null)
        {
            ryzen.pciMutex = Native.CreateMutex(0, false, @"Global\Access_PCI");
            if (ryzen.pciMutex != 0)
            {
                uint lockResult = Native.WaitForSingleObject(ryzen.pciMutex, 50);
                if (lockResult == Native.WaitObject0 || lockResult == Native.WaitAbandoned)
                {
                    Span<ulong> result = stackalloc ulong[2];
                    bool known = ryzen.smu.Read("ioctl_resolve_pm_table", [], result) &&
                                 result[0] == profile.Version && result[1] != 0;
                    Native.ReleaseMutex(ryzen.pciMutex);
                    if (known)
                    {
                        ryzen.msr = PawnModule.Open("AMDFamily17.bin", out _);
                        return ryzen;
                    }
                }
            }
            else if (Marshal.GetLastPInvokeError() == Native.ErrorAccessDenied)
            {
                accessDenied = true;
            }
        }
        ryzen.smu?.Dispose();
        ryzen.smu = null;
        if (ryzen.pciMutex != 0)
        {
            Native.CloseHandle(ryzen.pciMutex);
            ryzen.pciMutex = 0;
        }
        return ryzen;
    }

    /// <summary>Read hardware P-state ratio without substituting nominal Windows frequency.</summary>
    private void CoreRatios()
    {
        bool granite = profile.Version != 0x380905;
        Array.Clear(ratios);
        var thread = Native.GetCurrentThread();
        Span<ulong> status = stackalloc ulong[1];
        for (int i = 0; i < affinity.Count; ++i)
        {
            var target = affinity[i];
            Native.GroupAffinity previous;
            if (!Native.SetThreadGroupAffinity(thread, &target, &previous))
                continue;
            bool sampled = msr!.Read("ioctl_read_msr", [0xc0010293], status);
            if (!Native.SetThreadGroupAffinity(thread, &previous, null))
                break;
            if (sampled)
                ratios[i] = Ratio(status[0], granite);
        }
    }

    internal static double Ratio(ulong status, bool granite)
    {
        uint divider = (uint)((status >> 8) & 0x3f);
        return granite ? (status & 0xfff) / 20.0 : divider != 0 ? 2.0 * (status & 0xff) / divider : 0;
    }

    /// <summary>Refresh the hardware telemetry table at most once per second.</summary>
    private void Refresh(Groups groups)
    {
        long now = Environment.TickCount64;
        if (now < nextSample)
            return;
        nextSample = now + 1000;
        if ((groups & Groups.Tuning) != 0 && msr != null)
            CoreRatios();
        uint lockResult = Native.WaitForSingleObject(pciMutex, 30);
        if (lockResult != Native.WaitObject0 && lockResult != Native.WaitAbandoned)
        {
            valid = false;
            return;
        }
        // Ask the SMU to copy sensor readings to RAM. No tuning commands are sent.
        Span<ulong> packed = stackalloc ulong[307];
        int cells = (profile.Floats + 1) / 2;
        valid = smu!.Read("ioctl_update_pm_table", [], []) &&
                smu.Read("ioctl_read_pm_table", [], packed[..cells]);
        Native.ReleaseMutex(pciMutex);
        if (valid)
            Unpack(packed[..cells], values);
    }

    /// <summary>Each 64-bit cell carries two little-endian floats.</summary>
    internal static void Unpack(ReadOnlySpan<ulong> cells, Span<float> values) =>
        MemoryMarshal.Cast<ulong, float>(cells).CopyTo(values);

    public void Read(Sample sample, Groups groups)
    {
        if (smu != null)
            Refresh(groups);
        Publish(sample, groups, profile, valid ? values : Unread, valid, ratios.AsSpan(0, affinity.Count));
    }

    /// <summary>Reject values outside the sensor's expected range.</summary>
    private static double Positive(double value, double limit) => value > 0 && value < limit ? value : double.NaN;

    /// <summary>Publish the known fields with nulls for unavailable or invalid readings.</summary>
    internal static void Publish(Sample sample, Groups groups, RyzenProfile p, float[] v, bool valid,
                                 ReadOnlySpan<double> ratios)
    {
        bool granite = p.Version != 0x380905;
        ulong key = Sample.Identity(Encoding.ASCII.GetBytes(p.Brand));
        if ((groups & Groups.Memory) != 0)
        {
            // The SMU reports average DRAM traffic in GB/s. The panel protocol uses B/s.
            double read = v[p.DramRead], write = v[p.DramWrite];
            sample.DeviceMetric("mem", key, "dram_read", null, valid && read >= 0 && read <= 200 ? read * 1e9 : double.NaN);
            sample.DeviceMetric("mem", key, "dram_write", null, valid && write >= 0 && write <= 200 ? write * 1e9 : double.NaN);
        }
        if ((groups & Groups.Cpu) != 0 && granite)
            sample.Put("cpu.tctl", "", v[11] > 0 && v[11] <= 115 ? v[11] : double.NaN);
        if ((groups & Groups.Tuning) != 0)
        {
            sample.Put("cpu.fclk", "", Positive(v[p.Fclk], 6000));
            sample.Put("mem.uclk", "", Positive(v[p.Uclk], 6000));
            sample.Put("mem.mclk", "", Positive(v[p.Mclk], 6000));
            sample.DeviceMetric("cpu", key, "soc_v", "CPU SoC", Positive(v[p.SocV], 2));
            for (int i = 0; i < ratios.Length; ++i)
                sample.DeviceMetric("cpu", key ^ (1UL << 62) ^ (ulong)i, "ratio", $"Windows core {i}",
                                    Positive(ratios[i], 90));
        }
        if (!granite)
        {
            if ((groups & Groups.Cpu) != 0)
                sample.DeviceMetric("cpu", key, "package_power", "CPU", Positive(v[1], 350));
            return;
        }
        if ((groups & Groups.Cpu) != 0)
            sample.Put("cpu.ppt", "", Positive(v[3], 500));
        if ((groups & Groups.Tuning) != 0)
        {
            ReadOnlySpan<(int Index, string Id, float Max)> fields =
            [
                (2, "ppt_limit", 500), (8, "tdc_limit", 500), (9, "tdc", 500),
                (10, "thermal_limit", 120), (63, "edc_limit", 500),
            ];
            foreach (var (index, id, max) in fields)
                sample.DeviceMetric("cpu", key, id, "CPU", Positive(v[index], max));
            sample.DeviceMetric("cpu", key, "ppt_pct", "CPU", v[2] > 0 ? 100.0 * Positive(v[3], 500) / v[2] : double.NaN);
            sample.DeviceMetric("cpu", key, "tdc_pct", "CPU", v[8] > 0 ? 100.0 * Positive(v[9], 500) / v[8] : double.NaN);
            if (p.Cores == 16)
                sample.DeviceMetric("cpu", key, "misc_v", "CPU", Positive(v[58], 2));
            // The Zen 5 SVI3 table reports VDD, SoC and Misc in five-float groups.
            ReadOnlySpan<string> currents = ["core_a", "soc_a", "misc_a"];
            for (int i = 0; i < currents.Length; ++i)
                sample.DeviceMetric("cpu", key, currents[i], "CPU", Positive(v[50 + 5 * i], 500));
            sample.Put("cpu.vcore", "", Positive(v[49], 2));
        }
        for (int i = 0; i < p.Cores; ++i)
        {
            var label = $"CPU core {i}";
            ulong core = key ^ (1UL << 63) ^ (ulong)i;
            if ((groups & Groups.Cpu) != 0)
                sample.DeviceMetric("cpu", core, "tctl", label, Positive(v[p.CoreTemp + i], 115));
            if ((groups & Groups.Tuning) != 0)
            {
                sample.DeviceMetric("cpu", core, "vcore", label, Positive(v[p.CoreVoltage + i], 2));
                sample.DeviceMetric("cpu", core, "core_power", label, Positive(v[p.CorePower + i], 100));
            }
        }
    }

    /// <summary>Release the signed modules and PCI mutex.</summary>
    public void Dispose()
    {
        smu?.Dispose();
        msr?.Dispose();
        smu = msr = null;
        if (pciMutex != 0)
            Native.CloseHandle(pciMutex);
        pciMutex = 0;
    }
}
