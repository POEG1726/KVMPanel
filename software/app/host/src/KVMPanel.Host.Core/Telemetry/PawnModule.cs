// Port of pc-telemetry pawn.c: official signed PawnIO modules loaded from next to the executable.

namespace KVMPanel.Host.Core.Telemetry;

/// <summary>A PawnIO module operation; faked in tests to simulate the hardware behind it.</summary>
internal interface IPawnExecutor
{
    /// <summary>Call a driver-validated module operation and check the returned cell count.</summary>
    bool Read(string operation, ReadOnlySpan<ulong> input, Span<ulong> output);
}

internal sealed unsafe class PawnModule : IPawnExecutor, IDisposable
{
    private const int EAccessDenied = unchecked((int)0x80070005);
    private nint library, executor;
    private delegate* unmanaged<nint, int> close;
    private delegate* unmanaged<nint, byte*, ulong*, nuint, ulong*, nuint, nuint*, int> execute;

    private PawnModule() { }

    /// <summary>Load a signed sensor module placed next to the collector.</summary>
    public static PawnModule? Open(string name, out bool accessDenied)
    {
        accessDenied = false;
        byte[] binary;
        try
        {
            var path = Path.Combine(AppContext.BaseDirectory, name);
            using var file = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read);
            if (file.Length < 1 || file.Length > 65536)
                return null;
            binary = new byte[file.Length];
            file.ReadExactly(binary);
        }
        catch (Exception exception) when (exception is IOException or UnauthorizedAccessException)
        {
            return null;
        }
        var programs = Environment.GetEnvironmentVariable("ProgramW6432");
        if (string.IsNullOrEmpty(programs))
            return null;
        var result = new PawnModule
        {
            library = Native.LoadLibraryEx(Path.Combine(programs, "PawnIO", "PawnIOLib.dll"), 0,
                                           Native.LoadLibrarySearchDllLoadDir | Native.LoadLibrarySearchSystem32),
        };
        if (result.library != 0)
        {
            var open = (delegate* unmanaged<nint*, int>)Native.GetProcAddress(result.library, "pawnio_open");
            var load = (delegate* unmanaged<nint, byte*, nuint, int>)Native.GetProcAddress(result.library, "pawnio_load");
            result.close = (delegate* unmanaged<nint, int>)Native.GetProcAddress(result.library, "pawnio_close");
            result.execute = (delegate* unmanaged<nint, byte*, ulong*, nuint, ulong*, nuint, nuint*, int>)
                Native.GetProcAddress(result.library, "pawnio_execute");
            if (open != null && load != null && result.close != null && result.execute != null)
            {
                nint handle;
                int status = open(&handle);
                result.executor = status >= 0 ? handle : 0;
                if (status >= 0)
                {
                    fixed (byte* data = binary)
                        status = load(result.executor, data, (nuint)binary.Length);
                }
                if (status >= 0)
                    return result;
                accessDenied = status == EAccessDenied;
            }
        }
        result.Dispose();
        return null;
    }

    public bool Read(string operation, ReadOnlySpan<ulong> input, Span<ulong> output)
    {
        if (executor == 0)
            return false;
        Span<byte> name = stackalloc byte[operation.Length + 1];
        for (int i = 0; i < operation.Length; ++i)
            name[i] = (byte)operation[i];
        nuint received = 0;
        fixed (byte* op = name)
        fixed (ulong* inCells = input)
        fixed (ulong* outCells = output)
        {
            return execute(executor, op, inCells, (nuint)input.Length, outCells, (nuint)output.Length, &received) >= 0 &&
                   received == (nuint)output.Length;
        }
    }

    public void Dispose()
    {
        if (executor != 0 && executor != Native.InvalidHandle)
            close(executor);
        executor = 0;
        if (library != 0)
            Native.FreeLibrary(library);
        library = 0;
    }
}

internal static class Hotspot
{
    /// <summary>Read the highest valid temperature channel in the Blackwell GPU die (hotspot.c).</summary>
    public static double Read(IPawnExecutor? pawn, uint bus, uint device, uint function)
    {
        if (pawn == null || bus > 255 || device > 31 || function > 7)
            return 0;
        Span<ulong> raw = stackalloc ulong[6];
        raw.Clear();
        if (!pawn.Read("ioctl_read_thermal_registers", [bus, device, function], raw))
            return 0;
        return Decode(raw);
    }

    /// <summary>Blackwell provides four die channels, a hardware maximum, and an average.</summary>
    internal static double Decode(ReadOnlySpan<ulong> raw)
    {
        double maximum = 0;
        for (int i = 0; i < 5; ++i)
        {
            if ((raw[i] & (1UL << 30)) == 0)
                continue;
            double degrees = (raw[i] & 0xffff) / 256.0;
            if (degrees > maximum && degrees < 150)
                maximum = degrees;
        }
        return maximum;
    }
}
