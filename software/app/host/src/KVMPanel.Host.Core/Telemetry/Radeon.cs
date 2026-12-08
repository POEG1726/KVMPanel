// Port of pc-telemetry radeon.c: supported Radeon sensors via the installed AMD display driver (ADL).

using System.Runtime.InteropServices;

namespace KVMPanel.Host.Core.Telemetry;

internal sealed unsafe class Radeon : IDisposable
{
    private const int NameSize = 256, PmLogCount = 256;

    [StructLayout(LayoutKind.Sequential)]
    internal struct Adapter
    {
        public int Size, Index;
        public fixed byte Udid[NameSize];
        public int Bus, Device, Function, Vendor;
        public fixed byte Name[NameSize];
        public fixed byte Display[NameSize];
        public int Present, Exists;
        public fixed byte Driver[NameSize];
        public fixed byte DriverExt[NameSize];
        public fixed byte Pnp[NameSize];
        public int DisplayIndex;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct PmLog
    {
        public int Size;
        /// <summary>Pairs of (supported, value).</summary>
        public fixed int Sensors[PmLogCount * 2];
    }

    private static readonly (int Index, Groups Group, string Field, double Scale)[] Fields =
    [
        (1, Groups.Gpu, "clock", 1), (2, Groups.Tuning, "mem_clock", 1),
        (8, Groups.Gpu, "temp", 1), (9, Groups.Junction, "mem_temp", 1),
        (19, Groups.Gpu, "load", 1), (21, Groups.Tuning, "core_v", 0.001),
        (22, Groups.Tuning, "memory_v", 0.001), (27, Groups.Hotspot, "hotspot", 1),
        (73, Groups.Gpu, "power", 1),
    ];

    private nint module, context;
    private delegate* unmanaged<nint, int> destroy;
    private delegate* unmanaged<nint, int, PmLog*, int> query;
    private delegate* unmanaged<nint, int*, int> count;
    private delegate* unmanaged<nint, Adapter*, int, int> adapters;
    private Adapter[] list = [];
    private long nextDiscovery;

    [UnmanagedCallersOnly]
    private static void* Allocate(int size) => size > 0 ? NativeMemory.Alloc((nuint)size) : null;

    private Radeon() { }

    public static Radeon? Open()
    {
        var radeon = new Radeon { module = Native.LoadLibraryEx("atiadlxx.dll", 0, Native.LoadLibrarySearchSystem32) };
        if (radeon.module != 0)
        {
            var create = (delegate* unmanaged<delegate* unmanaged<int, void*>, int, nint*, int>)
                Native.GetProcAddress(radeon.module, "ADL2_Main_Control_Create");
            radeon.destroy = (delegate* unmanaged<nint, int>)Native.GetProcAddress(radeon.module, "ADL2_Main_Control_Destroy");
            radeon.query = (delegate* unmanaged<nint, int, PmLog*, int>)
                Native.GetProcAddress(radeon.module, "ADL2_New_QueryPMLogData_Get");
            radeon.count = (delegate* unmanaged<nint, int*, int>)
                Native.GetProcAddress(radeon.module, "ADL2_Adapter_NumberOfAdapters_Get");
            radeon.adapters = (delegate* unmanaged<nint, Adapter*, int, int>)
                Native.GetProcAddress(radeon.module, "ADL2_Adapter_AdapterInfo_Get");
            nint created = 0;
            if (create != null && radeon.destroy != null && radeon.query != null && radeon.count != null &&
                radeon.adapters != null && create(&Allocate, 1, &created) == 0 && created != 0)
            {
                radeon.context = created;
                return radeon;
            }
        }
        radeon.Dispose();
        return null;
    }

    /// <summary>Refresh active adapter topology away from the regular sampling path.</summary>
    private void Discover()
    {
        int entries = 0;
        if (count(context, &entries) != 0 || entries < 0 || entries > 256)
            return;
        if (entries == 0)
        {
            list = [];
            return;
        }
        var next = new Adapter[entries];
        for (int i = 0; i < entries; ++i)
            next[i].Size = sizeof(Adapter);
        fixed (Adapter* data = next)
        {
            if (adapters(context, data, entries * sizeof(Adapter)) != 0)
                return;
        }
        list = next;
    }

    public void Read(Sample sample, Groups groups)
    {
        long now = Environment.TickCount64;
        if (now >= nextDiscovery)
        {
            Discover();
            nextDiscovery = now + 10000;
        }
        for (int i = 0; i < list.Length; ++i)
        {
            ref var adapter = ref list[i];
            if (adapter.Exists == 0 || adapter.Bus < 0 || (adapter.Vendor != 1002 && adapter.Vendor != 0x1002))
                continue;
            bool seen = false;
            for (int j = 0; j < i && !seen; ++j)
            {
                ref var previous = ref list[j];
                seen = previous.Exists != 0 && previous.Bus == adapter.Bus &&
                       previous.Device == adapter.Device && previous.Function == adapter.Function;
            }
            if (seen)
                continue;
            ulong key = Key(adapter.Bus, adapter.Device, adapter.Function);
            sample.DeviceSeen("gpu", key);
            PmLog log = default;
            log.Size = sizeof(PmLog);
            if (query(context, adapter.Index, &log) != 0)
                continue;
            string label = "AMD Radeon";
            fixed (byte* name = adapter.Name)
                label = Native.Decode(new ReadOnlySpan<byte>(name, NameSize), 0, 80) ?? label;
            Publish(sample, groups, label, key, new ReadOnlySpan<int>(log.Sensors, PmLogCount * 2));
        }
    }

    internal static ulong Key(int bus, int device, int function)
    {
        Span<int> pci = [0x1002, bus, device, function];
        return Sample.Identity(MemoryMarshal.AsBytes(pci));
    }

    /// <summary>Publish the PM log fields this panel shows; temperatures outside (0, 150) are dropped.</summary>
    internal static void Publish(Sample sample, Groups groups, string label, ulong key, ReadOnlySpan<int> sensors)
    {
        foreach (var (id, group, field, scale) in Fields)
        {
            if ((groups & group) == 0 || sensors[id * 2] == 0)
                continue;
            int value = sensors[id * 2 + 1];
            if ((id == 8 || id == 9 || id == 27) && (value <= 0 || value >= 150))
                continue;
            sample.DeviceMetric("gpu", key, field, label, value * scale);
        }
    }

    public void Dispose()
    {
        if (context != 0 && destroy != null)
            destroy(context);
        context = 0;
        if (module != 0)
            Native.FreeLibrary(module);
        module = 0;
    }
}
