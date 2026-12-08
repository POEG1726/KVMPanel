// Win32 imports for the BCLK Windows port (sit_bclk_win.c, pawn.c, bclk.c's bclk_open_inpout).

using System.Runtime.InteropServices;

namespace KVMPanel.Host.Core.Bclk;

internal static unsafe partial class BclkNative
{
    public const uint WaitObject0 = 0, WaitAbandoned0 = 0x80, WaitTimeout = 0x102;
    public const uint Synchronize = 0x00100000, MutexModifyState = 0x0001;
    public const uint LoadLibrarySearchDllLoadDir = 0x100, LoadLibrarySearchSystem32 = 0x800;
    public const uint GenericRead = 0x80000000, GenericWrite = 0x40000000, OpenExisting = 3,
        FileAttributeNormal = 0x80;
    public const int EAccessDenied = unchecked((int)0x80070005);

    [LibraryImport("kernel32.dll", SetLastError = true)]
    public static partial uint GetSystemFirmwareTable(uint provider, uint tableId, byte* buffer, uint size);

    [LibraryImport("kernel32.dll", EntryPoint = "CreateMutexExW", SetLastError = true, StringMarshalling = StringMarshalling.Utf16)]
    public static partial nint CreateMutexEx(nint attributes, string name, uint flags, uint access);

    [LibraryImport("kernel32.dll", SetLastError = true)]
    public static partial uint WaitForMultipleObjects(uint count, nint* handles, [MarshalAs(UnmanagedType.Bool)] bool waitAll, uint milliseconds);

    [LibraryImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static partial bool ReleaseMutex(nint mutex);

    [LibraryImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static partial bool CloseHandle(nint handle);

    [LibraryImport("kernel32.dll", EntryPoint = "LoadLibraryExW", SetLastError = true, StringMarshalling = StringMarshalling.Utf16)]
    public static partial nint LoadLibraryEx(string path, nint file, uint flags);

    [LibraryImport("kernel32.dll", EntryPoint = "GetModuleHandleExW", SetLastError = true, StringMarshalling = StringMarshalling.Utf16)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static partial bool GetModuleHandleEx(uint flags, string name, out nint module);

    [LibraryImport("kernel32.dll", SetLastError = true, StringMarshalling = StringMarshalling.Utf8)]
    public static partial nint GetProcAddress(nint module, string name);

    [LibraryImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static partial bool FreeLibrary(nint module);

    [LibraryImport("kernel32.dll", EntryPoint = "CreateFileW", SetLastError = true, StringMarshalling = StringMarshalling.Utf16)]
    public static partial nint CreateFile(string name, uint access, uint share, nint security, uint disposition,
                                          uint flags, nint template);

    [LibraryImport("kernel32.dll", EntryPoint = "OutputDebugStringW", StringMarshalling = StringMarshalling.Utf16)]
    public static partial void OutputDebugString(string text);

    /// <summary>A file next to the running executable, as GetModuleFileNameW(NULL) + name in C.</summary>
    public static string? BesideExecutable(string name)
    {
        var directory = Path.GetDirectoryName(Environment.ProcessPath);
        return directory is null ? null : Path.Combine(directory, name);
    }
}

/// <summary>Port of pawn.c: an official signed PawnIO module loaded from the executable's directory.</summary>
internal sealed unsafe class PawnModule : IDisposable
{
    private nint library, executor;
    private delegate* unmanaged<nint, int> close;
    private delegate* unmanaged<nint, byte*, ulong*, nuint, ulong*, nuint, nuint*, int> execute;

    private PawnModule() { }

    /// <summary>Load a signed module placed next to the executable; null when unavailable.</summary>
    public static PawnModule? Open(string name, out bool accessDenied)
    {
        accessDenied = false;
        var path = BclkNative.BesideExecutable(name);
        byte[] binary;
        try
        {
            if (path is null)
                return null;
            var info = new FileInfo(path);
            if (!info.Exists || info.Length < 1 || info.Length > 65536)
                return null;
            binary = File.ReadAllBytes(path);
        }
        catch (IOException) { return null; }
        catch (UnauthorizedAccessException) { return null; }
        var programs = Environment.GetEnvironmentVariable("ProgramW6432");
        if (string.IsNullOrEmpty(programs))
            return null;
        var result = new PawnModule
        {
            library = BclkNative.LoadLibraryEx(Path.Combine(programs, "PawnIO", "PawnIOLib.dll"), 0,
                                               BclkNative.LoadLibrarySearchDllLoadDir | BclkNative.LoadLibrarySearchSystem32),
        };
        if (result.library != 0)
        {
            var open = (delegate* unmanaged<nint*, int>)BclkNative.GetProcAddress(result.library, "pawnio_open");
            var load = (delegate* unmanaged<nint, byte*, nuint, int>)BclkNative.GetProcAddress(result.library, "pawnio_load");
            result.close = (delegate* unmanaged<nint, int>)BclkNative.GetProcAddress(result.library, "pawnio_close");
            result.execute = (delegate* unmanaged<nint, byte*, ulong*, nuint, ulong*, nuint, nuint*, int>)
                BclkNative.GetProcAddress(result.library, "pawnio_execute");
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
                accessDenied = status == BclkNative.EAccessDenied;
            }
        }
        result.Dispose();
        return null;
    }

    /// <summary>Call a driver-validated module operation and check the returned cell count.</summary>
    public bool Execute(string operation, ReadOnlySpan<ulong> input, Span<ulong> output)
    {
        if (execute == null)
            return false;
        int length = System.Text.Encoding.ASCII.GetByteCount(operation);
        Span<byte> name = stackalloc byte[length + 1];
        System.Text.Encoding.ASCII.GetBytes(operation, name);
        name[length] = 0;
        nuint received = 0;
        int status;
        fixed (byte* n = name)
        fixed (ulong* i = input)
        fixed (ulong* o = output)
            status = execute(executor, n, i, (nuint)input.Length, o, (nuint)output.Length, &received);
        return status >= 0 && received == (nuint)output.Length;
    }

    public void Dispose()
    {
        if (executor != 0 && executor != -1 && close != null)
            close(executor);
        executor = 0;
        if (library != 0)
            BclkNative.FreeLibrary(library);
        library = 0;
        close = null;
        execute = null;
    }
}
