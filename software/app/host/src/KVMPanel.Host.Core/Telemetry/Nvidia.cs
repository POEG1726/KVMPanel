// Port of the NVML and NVAPI parts of pc-telemetry sources.c: read-only NVIDIA sensor entry points.

using System.Runtime.InteropServices;

namespace KVMPanel.Host.Core.Telemetry;

/// <summary>NVIDIA user-mode management library, resolved from driver installation locations.</summary>
internal sealed unsafe class Nvml : IDisposable
{
    public const int GraphicsClock = 0, MemoryClock = 2, MemoryTempField = 82;

    [StructLayout(LayoutKind.Sequential)]
    public struct Utilization { public uint Gpu, Memory; }

    [StructLayout(LayoutKind.Sequential)]
    public struct MemoryInfo { public ulong Total, Free, Used; }

    [StructLayout(LayoutKind.Sequential)]
    public struct PciInfo
    {
        public fixed byte LegacyBus[16];
        public uint Domain, Bus, Device, PciId, SubsystemId;
        public fixed byte BusId[32];
    }

    /// <summary>nvmlFieldValue_t: 40 bytes with an 8-byte value union at offset 32.</summary>
    [StructLayout(LayoutKind.Explicit, Size = 40)]
    public struct Field
    {
        [FieldOffset(0)] public uint Id;
        [FieldOffset(4)] public uint Scope;
        [FieldOffset(8)] public long Timestamp;
        [FieldOffset(16)] public long Latency;
        [FieldOffset(24)] public int Type;
        [FieldOffset(28)] public int Status;
        [FieldOffset(32)] public double Real;
        [FieldOffset(32)] public uint UInt;
        [FieldOffset(32)] public ulong ULong;
        [FieldOffset(32)] public long SLong;
        [FieldOffset(32)] public int SInt;
    }

    private nint module;
    public delegate* unmanaged<int> Shutdown;
    public delegate* unmanaged<uint*, int> Count;
    public delegate* unmanaged<uint, nint*, int> Handle;
    public delegate* unmanaged<nint, byte*, uint, int> Uuid;
    public delegate* unmanaged<nint, byte*, uint, int> Name;
    public delegate* unmanaged<nint, int, uint*, int> Temperature;
    public delegate* unmanaged<nint, Utilization*, int> UtilizationRates;
    public delegate* unmanaged<nint, MemoryInfo*, int> Memory;
    public delegate* unmanaged<nint, uint*, int> Power;
    public delegate* unmanaged<nint, uint*, int> PowerLimit;
    public delegate* unmanaged<nint, int, uint*, int> Clock;
    public delegate* unmanaged<nint, int, Field*, int> Fields;
    public delegate* unmanaged<nint, PciInfo*, int> Pci;

    private Nvml() { }

    public static Nvml? Open()
    {
        var nv = new Nvml { module = Native.LoadLibraryEx("nvml.dll", 0, Native.LoadLibrarySearchSystem32) };
        var programs = Environment.GetEnvironmentVariable("ProgramW6432");
        if (nv.module == 0 && !string.IsNullOrEmpty(programs))
            nv.module = Native.LoadLibraryEx(Path.Combine(programs, "NVIDIA Corporation", "NVSMI", "nvml.dll"), 0,
                                             Native.LoadLibrarySearchDllLoadDir | Native.LoadLibrarySearchSystem32);
        if (nv.module == 0)
            return null;
        nint Get(string symbol) => Native.GetProcAddress(nv.module, symbol);
        var init = (delegate* unmanaged<int>)Get("nvmlInit_v2");
        nv.Shutdown = (delegate* unmanaged<int>)Get("nvmlShutdown");
        nv.Count = (delegate* unmanaged<uint*, int>)Get("nvmlDeviceGetCount_v2");
        nv.Handle = (delegate* unmanaged<uint, nint*, int>)Get("nvmlDeviceGetHandleByIndex_v2");
        nv.Uuid = (delegate* unmanaged<nint, byte*, uint, int>)Get("nvmlDeviceGetUUID");
        nv.Name = (delegate* unmanaged<nint, byte*, uint, int>)Get("nvmlDeviceGetName");
        nv.Temperature = (delegate* unmanaged<nint, int, uint*, int>)Get("nvmlDeviceGetTemperature");
        nv.UtilizationRates = (delegate* unmanaged<nint, Utilization*, int>)Get("nvmlDeviceGetUtilizationRates");
        nv.Memory = (delegate* unmanaged<nint, MemoryInfo*, int>)Get("nvmlDeviceGetMemoryInfo");
        nv.Power = (delegate* unmanaged<nint, uint*, int>)Get("nvmlDeviceGetPowerUsage");
        nv.PowerLimit = (delegate* unmanaged<nint, uint*, int>)Get("nvmlDeviceGetEnforcedPowerLimit");
        nv.Clock = (delegate* unmanaged<nint, int, uint*, int>)Get("nvmlDeviceGetClockInfo");
        nv.Fields = (delegate* unmanaged<nint, int, Field*, int>)Get("nvmlDeviceGetFieldValues");
        nv.Pci = (delegate* unmanaged<nint, PciInfo*, int>)Get("nvmlDeviceGetPciInfo_v3");
        if (init == null || nv.Shutdown == null || nv.Count == null || nv.Handle == null || nv.Uuid == null ||
            init() != 0)
        {
            Native.FreeLibrary(nv.module);
            nv.module = 0;
            return null;
        }
        return nv;
    }

    /// <summary>Decode NVML's tagged memory-temperature value.</summary>
    internal static double FieldValue(in Field field) => field.Type switch
    {
        0 => field.Real,
        1 => field.UInt,
        2 => (uint)field.ULong, // unsigned long is 32-bit on Windows
        3 => field.ULong,
        4 => field.SLong,
        5 => field.SInt,
        _ => -1000.0,
    };

    /// <summary>The PCI function from "domain:bus:device.function" (hex), 0 without a dot.</summary>
    internal static uint PciFunction(ReadOnlySpan<byte> busId)
    {
        var text = Native.CString(busId);
        int dot = text.LastIndexOf((byte)'.');
        if (dot < 0)
            return 0;
        uint value = 0;
        foreach (var ch in text[(dot + 1)..])
        {
            int digit = ch is >= (byte)'0' and <= (byte)'9' ? ch - '0' :
                        ch is >= (byte)'a' and <= (byte)'f' ? ch - 'a' + 10 :
                        ch is >= (byte)'A' and <= (byte)'F' ? ch - 'A' + 10 : -1;
            if (digit < 0)
                break;
            value = value * 16 + (uint)digit;
        }
        return value;
    }

    public void Dispose()
    {
        if (module == 0)
            return;
        Shutdown();
        Native.FreeLibrary(module);
        module = 0;
    }
}

/// <summary>Only read-only sensor functions from the installed NVIDIA display driver.</summary>
internal sealed unsafe class NvApi : IDisposable
{
    /// <summary>NV_GPU_THERMAL query block: version, mask, 8 reserved and 32 temperature channels (168 bytes).</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct Thermals
    {
        public uint Version, Mask;
        public fixed int Reserved[8];
        public fixed int Temperature[32];
    }

    private nint module;
    private delegate* unmanaged<int> unload;
    public delegate* unmanaged<nint*, uint*, int> Enumerate;
    public delegate* unmanaged<nint, byte*, int> Name;
    public delegate* unmanaged<nint, uint*, int> Bus;
    public delegate* unmanaged<nint, uint*, int> Slot;
    public delegate* unmanaged<nint, Thermals*, int> Thermal;

    private NvApi() { }

    public static NvApi? Open()
    {
        var api = new NvApi { module = Native.LoadLibraryEx("nvapi64.dll", 0, Native.LoadLibrarySearchSystem32) };
        if (api.module == 0)
            return null;
        var query = (delegate* unmanaged<uint, nint>)Native.GetProcAddress(api.module, "nvapi_QueryInterface");
        if (query != null)
        {
            var init = (delegate* unmanaged<int>)query(0x0150e828);
            api.unload = (delegate* unmanaged<int>)query(0xd22bdd7e);
            api.Enumerate = (delegate* unmanaged<nint*, uint*, int>)query(0xe5ac921f);
            api.Name = (delegate* unmanaged<nint, byte*, int>)query(0xceee8e9f);
            api.Bus = (delegate* unmanaged<nint, uint*, int>)query(0x1be0b8e5);
            api.Slot = (delegate* unmanaged<nint, uint*, int>)query(0x2a0a350f);
            api.Thermal = (delegate* unmanaged<nint, Thermals*, int>)query(0x65fe3aad);
            if (init != null && api.Enumerate != null && api.Name != null && api.Bus != null && api.Slot != null &&
                init() == 0)
                return api;
        }
        Native.FreeLibrary(api.module);
        return null;
    }

    /// <summary>NVAPI reports signed 8.8-style degrees, including 0xff00 for unavailable.</summary>
    internal static double Celsius(int raw)
    {
        double degrees = raw / 256.0;
        return degrees > 0 && degrees < 150 ? degrees : 0;
    }

    /// <summary>The VRAM thermal channel by architecture; null for GPUs without a known map.</summary>
    internal static int? MemoryChannel(string name, out bool blackwell)
    {
        blackwell = name.Contains("GeForce RTX 50", StringComparison.Ordinal) ||
                    name.Contains("Blackwell", StringComparison.Ordinal);
        if (blackwell)
            return 2;
        if (name.Contains("GeForce RTX 40", StringComparison.Ordinal))
            return 7;
        if (name.Contains("GeForce RTX 30", StringComparison.Ordinal))
            return 9;
        return null;
    }

    public void Dispose()
    {
        if (module == 0)
            return;
        if (unload != null)
            unload();
        Native.FreeLibrary(module);
        module = 0;
    }
}
