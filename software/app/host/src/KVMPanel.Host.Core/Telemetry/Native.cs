// Win32 declarations shared by the telemetry sources (ports of the C headers they use).

using System.Runtime.InteropServices;
using System.Runtime.Intrinsics.X86;
using System.Text;

namespace KVMPanel.Host.Core.Telemetry;

internal static partial class Native
{
    public const uint LoadLibrarySearchDllLoadDir = 0x100, LoadLibrarySearchSystem32 = 0x800;
    public const uint WaitObject0 = 0, WaitAbandoned = 0x80;
    public const int ErrorAccessDenied = 5;
    public const uint GenericRead = 0x80000000, GenericWrite = 0x40000000;
    public const uint FileShareRead = 1, FileShareWrite = 2, OpenExisting = 3;
    public const uint InvalidFileAttributes = 0xffffffff;
    public static readonly nint InvalidHandle = -1;

    [LibraryImport("kernel32.dll", EntryPoint = "LoadLibraryExW", StringMarshalling = StringMarshalling.Utf16)]
    public static partial nint LoadLibraryEx(string path, nint file, uint flags);

    [LibraryImport("kernel32.dll", StringMarshalling = StringMarshalling.Utf8)]
    public static partial nint GetProcAddress(nint module, string name);

    [LibraryImport("kernel32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static partial bool FreeLibrary(nint module);

    [LibraryImport("kernel32.dll", EntryPoint = "GetModuleHandleExW", StringMarshalling = StringMarshalling.Utf16)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static partial bool GetModuleHandleEx(uint flags, string name, out nint module);

    [LibraryImport("kernel32.dll", EntryPoint = "GetFileAttributesW", StringMarshalling = StringMarshalling.Utf16)]
    public static partial uint GetFileAttributes(string path);

    [LibraryImport("kernel32.dll", EntryPoint = "CreateFileW", StringMarshalling = StringMarshalling.Utf16)]
    public static partial nint CreateFile(string path, uint access, uint share, nint security,
                                          uint disposition, uint flags, nint template);

    [LibraryImport("kernel32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static partial bool CloseHandle(nint handle);

    [LibraryImport("kernel32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static unsafe partial bool DeviceIoControl(nint device, uint code, void* input, uint inputSize,
                                                     void* output, uint outputSize, out uint returned, nint overlapped);

    [LibraryImport("kernel32.dll", EntryPoint = "CreateMutexW", SetLastError = true, StringMarshalling = StringMarshalling.Utf16)]
    public static partial nint CreateMutex(nint security, [MarshalAs(UnmanagedType.Bool)] bool owner, string name);

    [LibraryImport("kernel32.dll")]
    public static partial uint WaitForSingleObject(nint handle, uint milliseconds);

    [LibraryImport("kernel32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static partial bool ReleaseMutex(nint mutex);

    [LibraryImport("kernel32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static partial bool GetSystemTimes(out long idle, out long kernel, out long user);

    [LibraryImport("kernel32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static partial bool GlobalMemoryStatusEx(ref MemoryStatus status);

    [LibraryImport("kernel32.dll")]
    public static unsafe partial uint GetSystemFirmwareTable(uint provider, uint id, void* buffer, uint size);

    [LibraryImport("kernel32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static unsafe partial bool GetLogicalProcessorInformationEx(int relationship, void* buffer, ref uint length);

    [LibraryImport("kernel32.dll")]
    public static partial nint GetCurrentThread();

    [LibraryImport("kernel32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static unsafe partial bool SetThreadGroupAffinity(nint thread, GroupAffinity* affinity, GroupAffinity* previous);

    [LibraryImport("kernel32.dll")]
    public static unsafe partial int MultiByteToWideChar(uint codePage, uint flags, byte* text, int length,
                                                         char* wide, int wideLength);

    [LibraryImport("kernel32.dll", StringMarshalling = StringMarshalling.Utf16)]
    public static partial int CompareStringOrdinal(string first, int firstLength, string second, int secondLength,
                                                   [MarshalAs(UnmanagedType.Bool)] bool ignoreCase);

    [StructLayout(LayoutKind.Sequential)]
    public struct MemoryStatus
    {
        public uint Length, MemoryLoad;
        public ulong TotalPhys, AvailPhys, TotalPageFile, AvailPageFile, TotalVirtual, AvailVirtual, AvailExtendedVirtual;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct GroupAffinity
    {
        public nuint Mask;
        public ushort Group;
        public ushort Reserved0, Reserved1, Reserved2;
    }

    /// <summary>A NUL-terminated byte string converted like MultiByteToWideChar into a wchar buffer of <paramref name="capacity"/>.</summary>
    public static unsafe string? Decode(ReadOnlySpan<byte> text, uint codePage, int capacity)
    {
        int end = text.IndexOf((byte)0);
        if (end < 0)
            return null;
        if (end == 0)
            return "";
        char* wide = stackalloc char[capacity];
        fixed (byte* bytes = text)
        {
            int length = MultiByteToWideChar(codePage, 0, bytes, end + 1, wide, capacity);
            return length > 0 ? new string(wide, 0, length - 1) : null;
        }
    }

    /// <summary>Bytes of a C string up to (not including) its terminator.</summary>
    public static ReadOnlySpan<byte> CString(ReadOnlySpan<byte> text)
    {
        int end = text.IndexOf((byte)0);
        return end < 0 ? text : text[..end];
    }

    public static bool IsAmd()
    {
        if (!X86Base.IsSupported)
            return false;
        var (eax, ebx, ecx, edx) = X86Base.CpuId(0, 0);
        return eax >= 1 && ebx == 0x68747541 && edx == 0x69746e65 && ecx == 0x444d4163;
    }

    /// <summary>The 48-byte CPUID brand string, trimmed at its terminator.</summary>
    public static string? CpuBrand()
    {
        if (!X86Base.IsSupported || (uint)X86Base.CpuId(unchecked((int)0x80000000), 0).Eax < 0x80000004)
            return null;
        Span<byte> brand = stackalloc byte[48];
        for (int i = 0; i < 3; ++i)
        {
            var (a, b, c, d) = X86Base.CpuId(unchecked((int)(0x80000002u + (uint)i)), 0);
            BitConverter.TryWriteBytes(brand[(i * 16)..], a);
            BitConverter.TryWriteBytes(brand[(i * 16 + 4)..], b);
            BitConverter.TryWriteBytes(brand[(i * 16 + 8)..], c);
            BitConverter.TryWriteBytes(brand[(i * 16 + 12)..], d);
        }
        return Encoding.Latin1.GetString(CString(brand));
    }
}
