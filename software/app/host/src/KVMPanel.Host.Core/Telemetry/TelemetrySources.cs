// Port of pc-telemetry sources.c: reusable Windows sensor providers and the reading cycle.

using System.Runtime.InteropServices;
using System.Text;

namespace KVMPanel.Host.Core.Telemetry;

public sealed unsafe class TelemetrySources : IDisposable
{
    private const int MaxGpuDevices = 64;

    private readonly record struct GpuIdentity(uint Domain, uint Bus, uint Device, uint Function, uint Index, ulong Key);

    private Nvml? nv;
    private NvApi? nvapi;
    private Radeon? radeon;
    private PawnModule? hotspot;
    private RyzenPm? ryzen;
    private Ddr5? ddr5;
    private bool hotspotAttempted, hotspotAccessDenied, ryzenAttempted, ryzenAccessDenied, ddr5Attempted, nvAttempted;
    private nint query, cpu, cpuClock, diskRead, diskWrite;
    private readonly Pdh.ArrayBuffer pdhBuffer = new(1024 * 1024);
    private long nextDiskTemperature;
    private readonly List<(ulong Id, short Temperature)> diskTemperatures = [];
    private List<(Guid Guid, ulong Rx, ulong Tx)> net = [];
    private long netMs;
    private nint wlan;
    private ulong idle, kernel, user;
    private long nextBclk;
    private double bclkMhz;
    private readonly bool hasBclk;
    private Groups lastGroups;

    public TelemetrySources() => hasBclk = FchBclk.Supported();

    /// <summary>Query the drive's composite temperature without requesting write access.</summary>
    private static bool DriveTemperature(string instance, out short temperature)
    {
        temperature = 0;
        if (!TryParseDisk(instance, out var disk))
            return false;
        var handle = Native.CreateFile($@"\\.\PhysicalDrive{disk}", 0, Native.FileShareRead | Native.FileShareWrite, 0,
                                       Native.OpenExisting, 0, 0);
        if (handle == Native.InvalidHandle)
            return false;
        // STORAGE_PROPERTY_QUERY { StorageDeviceTemperatureProperty, PropertyStandardQuery }.
        Span<int> query = [52, 0, 0];
        byte* output = stackalloc byte[1024];
        bool ok;
        uint size;
        fixed (int* input = query)
            ok = Native.DeviceIoControl(handle, 0x002D1400, input, 12, output, 1024, out size, 0);
        Native.CloseHandle(handle);
        // STORAGE_TEMPERATURE_DATA_DESCRIPTOR is 40 bytes: InfoCount at 12, TemperatureInfo[0].Temperature at 26.
        if (!ok || size < 40 || *(ushort*)(output + 12) == 0)
            return false;
        temperature = *(short*)(output + 26);
        return temperature > -100 && temperature < 150;
    }

    /// <summary>wcstoul on the PDH instance name ("0 C: D:"): leading digits followed by the end or a space.</summary>
    internal static bool TryParseDisk(string instance, out ulong disk)
    {
        disk = 0;
        int end = 0;
        while (end < instance.Length && char.IsAsciiDigit(instance[end]))
            disk = disk * 10 + (ulong)(instance[end++] - '0');
        return end > 0 && (end == instance.Length || instance[end] == ' ');
    }

    /// <summary>Decode the VRAM channel by architecture. On Blackwell channel 1 is the core, not hotspot.</summary>
    private bool NvApiTemperatures(Sample sample, Groups groups, ReadOnlySpan<GpuIdentity> identities)
    {
        var api = nvapi;
        if (api == null)
            return true;
        var devices = stackalloc nint[MaxGpuDevices];
        uint count = 0;
        if (api.Enumerate(devices, &count) != 0 || count > MaxGpuDevices)
            return false;
        bool complete = true;
        byte* name = stackalloc byte[64];
        uint* pci = stackalloc uint[2];
        for (uint i = 0; i < count; ++i)
        {
            new Span<byte>(name, 64).Clear();
            if (api.Name(devices[i], name) != 0 || api.Bus(devices[i], &pci[0]) != 0 || api.Slot(devices[i], &pci[1]) != 0)
            {
                complete = false;
                continue;
            }
            var nameBytes = new ReadOnlySpan<byte>(name, 64);
            var text = Encoding.Latin1.GetString(Native.CString(nameBytes));
            if (NvApi.MemoryChannel(text, out bool blackwell) is not { } memoryChannel)
                continue;
            uint mask = 1u << memoryChannel | 1u << 1;
            NvApi.Thermals block = default;
            block.Version = (2u << 16) | (uint)sizeof(NvApi.Thermals);
            block.Mask = mask;
            bool thermalOk = api.Thermal != null && api.Thermal(devices[i], &block) == 0;
            ulong key = Sample.Identity(new ReadOnlySpan<byte>(pci, 8));
            int sameBus = 0, found = 0;
            for (int j = 0; j < identities.Length; ++j)
            {
                if (identities[j].Bus == pci[0])
                {
                    ++sameBus;
                    found = j;
                }
            }
            if (sameBus == 1)
                key = identities[found].Key;
            sample.DeviceSeen("gpu", key);
            var label = Native.Decode(nameBytes, 65001, 80) ?? "NVIDIA GPU";
            if ((groups & Groups.Junction) != 0)
            {
                double value = thermalOk ? NvApi.Celsius(block.Temperature[memoryChannel]) : 0;
                double junction = value > 0 ? value : double.NaN;
                sample.DeviceMetric("gpu", key, "mem_junction", label, junction);
                if (sameBus == 1 ? identities[found].Index == 0 : i == 0)
                    sample.Put("gpu.mem_junction", "", junction);
            }
            if ((groups & Groups.Gpu) != 0 && thermalOk && blackwell)
            {
                double value = NvApi.Celsius(block.Temperature[1]);
                if (value != 0)
                    sample.DeviceMetric("gpu", key, "temp", label, value);
            }
            if ((groups & Groups.Hotspot) != 0)
            {
                double value = 0;
                if (blackwell && sameBus == 1 && identities[found].Domain == 0)
                {
                    if (!hotspotAttempted)
                    {
                        hotspotAttempted = true;
                        hotspot = PawnModule.Open("Nvidia.bin", out hotspotAccessDenied);
                    }
                    sample.HotspotAccessDenied = hotspotAccessDenied;
                    value = Hotspot.Read(hotspot, identities[found].Bus, identities[found].Device, identities[found].Function);
                }
                else if (thermalOk && !blackwell)
                {
                    value = NvApi.Celsius(block.Temperature[1]);
                }
                sample.DeviceMetric("gpu", key, "hotspot", label, value > 0 ? value : double.NaN);
            }
        }
        return complete;
    }

    private void GpuSample(Sample sample, Groups groups)
    {
        if (!nvAttempted)
        {
            nvAttempted = true;
            nv = Nvml.Open();
            nvapi = NvApi.Open();
            radeon = Radeon.Open();
        }
        uint count = 0;
        var identities = new GpuIdentity[MaxGpuDevices];
        int known = 0;
        bool complete = true;
        if (nv != null && nv.Count(&count) != 0)
        {
            count = 0;
            complete = false;
        }
        byte* uuid = stackalloc byte[96];
        byte* name = stackalloc byte[128];
        for (uint i = 0; i < count && i < MaxGpuDevices; ++i)
        {
            var n = nv!;
            nint device;
            uint value;
            new Span<byte>(uuid, 96).Clear();
            new Span<byte>(name, 128).Clear();
            if (n.Handle(i, &device) != 0 || n.Uuid(device, uuid, 96) != 0)
            {
                complete = false;
                continue;
            }
            string label = "NVIDIA GPU";
            if (n.Name != null && n.Name(device, name, 128) == 0)
                label = Native.Decode(new ReadOnlySpan<byte>(name, 128), 65001, 128) ?? label;
            ulong key = Sample.Identity(Native.CString(new ReadOnlySpan<byte>(uuid, 96)));
            sample.DeviceSeen("gpu", key);
            Nvml.PciInfo pci;
            if (n.Pci != null && n.Pci(device, &pci) == 0)
            {
                uint function = Nvml.PciFunction(new ReadOnlySpan<byte>(pci.BusId, 32));
                identities[known++] = new GpuIdentity(pci.Domain, pci.Bus, pci.Device, function, i, key);
            }
            if ((groups & Groups.Gpu) != 0)
            {
                if (n.Temperature != null && n.Temperature(device, 0, &value) == 0)
                {
                    sample.DeviceMetric("gpu", key, "temp", label, value);
                    if (i == 0) sample.Put("gpu.temp", "", value);
                }
                Nvml.Utilization load;
                if (n.UtilizationRates != null && n.UtilizationRates(device, &load) == 0)
                {
                    sample.DeviceMetric("gpu", key, "load", label, load.Gpu);
                    if (i == 0) sample.Put("gpu.load", "", load.Gpu);
                }
                Nvml.MemoryInfo memory;
                if (n.Memory != null && n.Memory(device, &memory) == 0)
                {
                    sample.DeviceMetric("gpu", key, "vram_used", label, memory.Used / 1e9);
                    sample.DeviceMetric("gpu", key, "vram_total", label, memory.Total / 1e9);
                    if (i == 0) sample.Put("gpu.vram_used", "", memory.Used / 1e9);
                }
                if (n.Clock != null && n.Clock(device, Nvml.GraphicsClock, &value) == 0)
                {
                    sample.DeviceMetric("gpu", key, "clock", label, value);
                    if (i == 0) sample.Put("gpu.clock", "", value);
                }
                if (n.Power != null && n.Power(device, &value) == 0)
                {
                    sample.DeviceMetric("gpu", key, "power", label, value / 1000.0);
                    if (i == 0) sample.Put("gpu.power", "", value / 1000.0);
                }
            }
            if ((groups & Groups.Tuning) != 0)
            {
                if (n.Clock != null && n.Clock(device, Nvml.MemoryClock, &value) == 0)
                    sample.DeviceMetric("gpu", key, "mem_clock", label, value);
                if (n.PowerLimit != null && n.PowerLimit(device, &value) == 0)
                    sample.DeviceMetric("gpu", key, "power_limit", label, value / 1000.0);
            }
            if ((groups & Groups.Junction) != 0 && n.Fields != null)
            {
                Nvml.Field field = default;
                field.Id = Nvml.MemoryTempField;
                if (n.Fields(device, 1, &field) == 0 && field.Status == 0)
                {
                    double temperature = Nvml.FieldValue(field);
                    if (temperature > 0 && temperature < 150)
                    {
                        sample.DeviceMetric("gpu", key, "mem_junction", label, temperature);
                        if (i == 0) sample.Put("gpu.mem_junction", "", temperature);
                    }
                }
            }
        }
        if (NvApiTemperatures(sample, groups, identities.AsSpan(0, known)) && complete && count <= MaxGpuDevices)
            sample.DeviceScan |= Groups.Gpu;
        radeon?.Read(sample, groups);
    }

    /// <summary>Reuse a single PDH query and buffer for enabled per-core and disk counters.</summary>
    private void ConfigurePdh(Groups groups)
    {
        if (query != 0)
            Pdh.CloseQuery(query);
        query = cpu = cpuClock = diskRead = diskWrite = 0;
        if ((groups & (Groups.Cpu | Groups.Storage)) == 0 || Pdh.OpenQuery(null, 0, out query) != 0)
        {
            query = 0;
            return;
        }
        if ((groups & Groups.Cpu) != 0)
        {
            Pdh.AddEnglishCounter(query, @"\Processor Information(*)\% Processor Time", 0, out cpu);
            Pdh.AddEnglishCounter(query, @"\Processor Information(_Total)\Processor Frequency", 0, out cpuClock);
        }
        if ((groups & Groups.Storage) != 0)
        {
            Pdh.AddEnglishCounter(query, @"\PhysicalDisk(*)\Disk Read Bytes/sec", 0, out diskRead);
            Pdh.AddEnglishCounter(query, @"\PhysicalDisk(*)\Disk Write Bytes/sec", 0, out diskWrite);
        }
    }

    private void PdhSample(Sample sample, nint counter, string kind, string field)
    {
        if (counter == 0)
            return;
        if (!pdhBuffer.Read(counter, out var items))
            return;
        bool isDiskRead = kind == "disk" && field == "read";
        if (isDiskRead)
            sample.DeviceScan |= Groups.Storage;
        long now = Environment.TickCount64;
        bool refreshTemperature = isDiskRead && now >= nextDiskTemperature;
        if (refreshTemperature)
        {
            nextDiskTemperature = now + 5000;
            diskTemperatures.Clear();
        }
        foreach (ref readonly var item in items)
        {
            var name = new string(item.Name);
            if (name.Contains("_Total", StringComparison.Ordinal) || item.FmtValue.CStatus == Pdh.CStatusNoInstance)
                continue;
            ulong id = Sample.Identity(MemoryMarshal.AsBytes(name.AsSpan()));
            sample.DeviceMetric(kind, id, field, name, Pdh.Valid(item.FmtValue) ? item.FmtValue.DoubleValue : double.NaN);
            if (!isDiskRead)
                continue;
            sample.DeviceSeen(kind, id);
            if (refreshTemperature && diskTemperatures.Count < 64 && DriveTemperature(name, out var temperature))
                diskTemperatures.Add((id, temperature));
            foreach (var (diskId, diskTemperature) in diskTemperatures)
            {
                if (diskId == id)
                    sample.DeviceMetric(kind, id, "temp", name, diskTemperature);
            }
        }
    }

    private void CpuSample(Sample sample)
    {
        double load = double.NaN;
        if (Native.GetSystemTimes(out var idleTime, out var kernelTime, out var userTime))
        {
            ulong i = (ulong)idleTime, k = (ulong)kernelTime, u = (ulong)userTime;
            if (kernel != 0 && k >= kernel && u >= user && i >= idle)
            {
                ulong total = (k - kernel) + (u - user);
                ulong idleTicks = i - idle;
                if (total != 0 && idleTicks <= total)
                    load = 100.0 * (total - idleTicks) / total;
            }
            idle = i;
            kernel = k;
            user = u;
        }
        sample.Put("cpu.load", "", load);
    }

    /// <summary>Read all exposed interfaces and calculate rates with monotonic time and 64-bit counters.</summary>
    private void NetSample(Sample sample)
    {
        if (IpHelper.GetIfTable2(out var table) != 0)
        {
            net.Clear();
            return;
        }
        long now = Environment.TickCount64;
        uint entries = *(uint*)table;
        var next = new List<(Guid, ulong, ulong)>((int)entries);
        var rows = (IpHelper.Row*)(table + IpHelper.TableRowsOffset);
        for (uint i = 0; i < entries; ++i)
        {
            var row = &rows[i];
            if (row->Type == IpHelper.SoftwareLoopback)
                continue;
            ulong key = Sample.Identity(new ReadOnlySpan<byte>(&row->InterfaceGuid, sizeof(Guid)));
            sample.DeviceSeen("net", key);
            var label = row->Alias[0] != 0 ? new string(row->Alias) : new string(row->Description);
            bool up = row->OperStatus == IpHelper.OperStatusUp;
            sample.DeviceMetric("net", key, "link", label, up ? 1.0 : 0.0);
            sample.DeviceMetric("net", key, "physical", label, (row->InterfaceAndOperStatusFlags & 1) != 0 ? 1.0 : 0.0);
            if (!up)
                continue;
            sample.DeviceMetric("net", key, "rx_link", label, row->ReceiveLinkSpeed);
            sample.DeviceMetric("net", key, "tx_link", label, row->TransmitLinkSpeed);
            if (now > netMs)
            {
                foreach (var (guid, rx, tx) in net)
                {
                    if (guid != row->InterfaceGuid)
                        continue;
                    double scale = 1000.0 / (now - netMs);
                    if (row->InOctets >= rx && row->OutOctets >= tx)
                    {
                        sample.DeviceMetric("net", key, "rx", label, (row->InOctets - rx) * scale);
                        sample.DeviceMetric("net", key, "tx", label, (row->OutOctets - tx) * scale);
                    }
                    break;
                }
            }
            next.Add((row->InterfaceGuid, row->InOctets, row->OutOctets));
            if (row->Type == IpHelper.Ieee80211)
            {
                if (wlan == 0 && Wlan.OpenHandle(2, 0, out _, out var handle) == 0)
                    wlan = handle;
                if (wlan != 0 && Wlan.QueryInterface(wlan, &row->InterfaceGuid, Wlan.CurrentConnection, 0,
                                                     out var size, out var connection, 0) == 0)
                {
                    if (size >= Wlan.ConnectionSize)
                        sample.DeviceMetric("net", key, "signal", label,
                                            *(uint*)((byte*)connection + Wlan.SignalQualityOffset));
                    Wlan.FreeMemory(connection);
                }
            }
        }
        IpHelper.FreeMibTable(table);
        net = next;
        netMs = now;
        sample.DeviceScan |= Groups.Network;
    }

    /// <summary>One reading cycle (sources_sample): begins and ends <paramref name="sample"/> itself.</summary>
    public void Read(Sample sample, Groups groups)
    {
        var changed = groups ^ lastGroups;
        sample.Begin((groups & Groups.All) != lastGroups);
        sample.HotspotAccessDenied = false;
        sample.RyzenAccessDenied = false;
        if ((changed & (Groups.Cpu | Groups.Storage)) != 0)
            ConfigurePdh(groups);
        if ((changed & Groups.Storage) != 0)
            nextDiskTemperature = 0;
        if ((changed & Groups.Cpu) != 0)
            kernel = 0;
        if ((changed & Groups.Tuning) != 0)
            nextBclk = 0;
        if ((changed & Groups.Network) != 0)
            net.Clear();
        lastGroups = groups & Groups.All;
        if ((groups & Groups.Memory) != 0)
        {
            if (!ddr5Attempted)
            {
                ddr5Attempted = true;
                ddr5 = Ddr5.Open();
            }
            ddr5?.Read(sample, (groups & Groups.ProbeAllPmicRails) != 0);
            var memory = new Native.MemoryStatus { Length = (uint)sizeof(Native.MemoryStatus) };
            bool valid = Native.GlobalMemoryStatusEx(ref memory);
            sample.Put("mem.used", "", valid ? (memory.TotalPhys - memory.AvailPhys) / 1e9 : double.NaN);
            sample.Put("mem.total", "", valid ? memory.TotalPhys / 1e9 : double.NaN);
        }
        if ((groups & Groups.Cpu) != 0)
            CpuSample(sample);
        if ((groups & (Groups.Cpu | Groups.Memory | Groups.Tuning)) != 0)
        {
            if (!ryzenAttempted)
            {
                ryzenAttempted = true;
                ryzen = RyzenPm.Open(out ryzenAccessDenied);
            }
            sample.RyzenAccessDenied = ryzenAccessDenied;
            ryzen?.Read(sample, groups);
        }
        if ((groups & Groups.Tuning) != 0 && hasBclk)
        {
            long now = Environment.TickCount64;
            if (now >= nextBclk)
            {
                bclkMhz = FchBclk.Read();
                nextBclk = now + 5000;
            }
            sample.Put("cpu.bclk", "", bclkMhz > 0 ? bclkMhz : double.NaN);
        }
        double clock = double.NaN;
        if (query != 0 && Pdh.CollectQueryData(query) == 0)
        {
            if (cpuClock != 0 && Pdh.GetFormattedCounterValue(cpuClock, Pdh.FormatDouble, null, out var value) == 0 &&
                Pdh.Valid(value) && value.DoubleValue > 0)
                clock = value.DoubleValue;
            PdhSample(sample, cpu, "cpu", "core_load");
            PdhSample(sample, diskRead, "disk", "read");
            PdhSample(sample, diskWrite, "disk", "write");
        }
        if ((groups & Groups.Cpu) != 0)
            sample.Put("cpu.clock", "", clock);
        if ((groups & Groups.Network) != 0)
            NetSample(sample);
        if ((groups & (Groups.Gpu | Groups.Junction | Groups.Hotspot | Groups.Tuning)) != 0)
            GpuSample(sample, groups);
        sample.End();
    }

    public void Dispose()
    {
        if (query != 0)
            Pdh.CloseQuery(query);
        query = 0;
        if (wlan != 0)
            Wlan.CloseHandle(wlan, 0);
        wlan = 0;
        nv?.Dispose();
        nvapi?.Dispose();
        radeon?.Dispose();
        hotspot?.Dispose();
        ryzen?.Dispose();
        ddr5?.Dispose();
        nv = null;
        nvapi = null;
        radeon = null;
        hotspot = null;
        ryzen = null;
        ddr5 = null;
        pdhBuffer.Dispose();
    }
}
