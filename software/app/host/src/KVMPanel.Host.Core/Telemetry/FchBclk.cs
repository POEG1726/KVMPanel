// Port of the read side of pc-telemetry bclk.c: the FCH internal PLL reference ("cpu.bclk").

using System.Runtime.Intrinsics.X86;

namespace KVMPanel.Host.Core.Telemetry;

public static class FchBclk
{
    /// <summary>Match the FCH clock layout on Vermeer, Raphael and Granite Ridge desktops.</summary>
    public static bool Supported()
    {
        if (!Native.IsAmd())
            return false;
        return Supported((uint)X86Base.CpuId(1, 0).Eax);
    }

    internal static bool Supported(uint id)
    {
        uint family = (id >> 8) & 0xf;
        if (family != 0xf)
            return false;
        uint extendedFamily = family + ((id >> 20) & 0xff);
        uint model = ((id >> 12) & 0xf0) | ((id >> 4) & 0xf);
        return (extendedFamily == 0x19 && (model >> 4 == 2 || model >> 4 == 6)) ||
               (extendedFamily == 0x1a && model >> 4 == 4);
    }

    /// <summary>Open the existing optional InpOut provider only when its device is already available.</summary>
    internal static nint OpenInpOut()
    {
        var path = Path.Combine(AppContext.BaseDirectory, "InpOutx64.dll");
        if (Native.GetModuleHandleEx(0, path, out var loaded))
            return loaded; // The SiTime RTC reader may already hold the device through this DLL.
        if (Native.GetFileAttributes(path) == Native.InvalidFileAttributes)
            return 0;

        // The vendor DLL may try to install its driver if the device is unavailable.
        var device = Native.CreateFile(@"\\.\inpoutx64", Native.GenericRead | Native.GenericWrite, 0, 0,
                                       Native.OpenExisting, 0x80, 0);
        if (device == Native.InvalidHandle)
            return 0;
        Native.CloseHandle(device);
        return Native.LoadLibraryEx(path, 0, Native.LoadLibrarySearchSystem32 | Native.LoadLibrarySearchDllLoadDir);
    }

    /// <summary>Read the programmed internal PLL reference through an already available InpOut device; 0 when unavailable.</summary>
    public static unsafe double Read()
    {
        var library = OpenInpOut();
        if (library == 0)
            return 0;
        var read = (delegate* unmanaged<nuint, uint*, int>)Native.GetProcAddress(library, "GetPhysLong");
        uint strap = 0, route = 0, pll = 0;
        bool ok = read != null &&
                  read(0xfed80e80u, &strap) != 0 && strap != uint.MaxValue && (strap & (1u << 17)) != 0 &&
                  read(0xfed80eacu, &route) != 0 && route != uint.MaxValue &&
                  (route & 0x00f00003u) != 0x00a00001u &&
                  read(0xfed80e10u, &pll) != 0;
        Native.FreeLibrary(library);
        return ok ? Decode(pll) : 0;
    }

    /// <summary>ZenStates-Core documents the CGPLLConfig3 index and 1/16 MHz fraction.</summary>
    internal static double Decode(uint pll)
    {
        uint index = (pll >> 4) & 0x1ff;
        uint integer = index ^ (index < 32 ? 100u : 164u);
        return integer >= 96 && integer <= 151 ? integer + ((pll >> 25) & 0xf) / 16.0 : 0;
    }
}
