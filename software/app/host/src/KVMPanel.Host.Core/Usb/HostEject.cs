// Port of pc-telemetry host_eject.c: safe removal of the board's virtual media (LUN 2).

using System.Runtime.InteropServices;
using static KVMPanel.Host.Core.Usb.UsbNative;

namespace KVMPanel.Host.Core.Usb;

internal static unsafe class HostEject
{
    private const int ShareLun = 2, MaxVolumes = 32;
    private const uint IOCTL_SCSI_GET_ADDRESS = 0x41018, IOCTL_STORAGE_GET_DEVICE_NUMBER = 0x2D1080,
        IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS = 0x560000, FSCTL_LOCK_VOLUME = 0x90018,
        FSCTL_DISMOUNT_VOLUME = 0x90020, IOCTL_STORAGE_EJECT_MEDIA = 0x2D4808, FILE_DEVICE_DISK = 7;
    private static readonly Guid DiskInterface = new("53f56307-b6bf-11d0-94f2-00a0c91efb8b");

    /// <summary>The USB composite parent of a collection, or zero when it cannot be identified.</summary>
    public static uint UsbParent(uint device)
    {
        const string prefix = "USB\\VID_1D6B&PID_0104\\";
        for (int depth = 0; device != 0 && depth < 32; ++depth)
        {
            var id = DeviceId(device);
            if (id == null)
                break;
            if (id.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
                return device;
            if (CM_Get_Parent(out var parent, device, 0) != CR_SUCCESS)
                break;
            device = parent;
        }
        return 0;
    }

    /// <summary>Keep the operation inside the response deadline and drain cancellation before releasing buffers.</summary>
    private static bool StorageControl(nint device, uint code, void* result, uint size, long deadline, out int error)
    {
        if (Environment.TickCount64 >= deadline)
        {
            error = ERROR_TIMEOUT;
            return false;
        }
        using var done = new ManualResetEvent(false);
        var operation = (NativeOverlapped*)NativeMemory.AllocZeroed((nuint)sizeof(NativeOverlapped));
        // The output buffer must outlive a cancelled request, so copy through native memory.
        var buffer = size > 0 ? NativeMemory.AllocZeroed(size) : null;
        try
        {
            operation->EventHandle = done.SafeWaitHandle.DangerousGetHandle();
            uint copied = 0;
            bool ok = DeviceIoControl(device, code, null, 0, buffer, size, &copied, operation);
            error = ok ? ERROR_SUCCESS : LastError;
            if (!ok && error == ERROR_IO_PENDING)
            {
                long now = Environment.TickCount64;
                bool signaled = done.WaitOne(now < deadline ? (int)Math.Min(deadline - now, int.MaxValue) : 0);
                if (signaled)
                {
                    ok = GetOverlappedResult(device, operation, out copied, false);
                    error = ok ? ERROR_SUCCESS : LastError;
                }
                else
                {
                    error = ERROR_TIMEOUT;
                    CancelIoEx(device, operation);
                    GetOverlappedResult(device, operation, out copied, true);
                }
            }
            if (ok && size > 0)
                Buffer.MemoryCopy(buffer, result, size, size);
            return ok;
        }
        finally
        {
            if (buffer != null)
                NativeMemory.Free(buffer);
            NativeMemory.Free(operation);
        }
    }

    private static nint StorageOpen(string path, uint access) =>
        CreateFile(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, 0);

    private static string StorageError(string fallback, int error) => error switch
    {
        ERROR_ACCESS_DENIED or ERROR_PRIVILEGE_NOT_HELD => "eject_access_denied",
        ERROR_TIMEOUT => "eject_timeout",
        ERROR_SHARING_VIOLATION or ERROR_LOCK_VIOLATION or ERROR_BUSY => "eject_busy",
        _ => fallback,
    };

    /// <summary>Validate both the USB device instance and the disk's SCSI address before writing anything.</summary>
    private static string? OpenShare(uint parent, long deadline, ref nint disk, ref uint number)
    {
        if (parent == 0)
            return "eject_device_unidentified";
        var guid = DiskInterface;
        var devices = SetupDiGetClassDevs(&guid, null, 0, DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
        if (devices == INVALID_HANDLE_VALUE)
            return "eject_device_unidentified";
        string? error = null;
        byte* address = stackalloc byte[8]; // SCSI_ADDRESS: Length, PortNumber, PathId, TargetId, Lun
        uint* device = stackalloc uint[3]; // STORAGE_DEVICE_NUMBER
        for (uint index = 0; error == null; ++index)
        {
            var entry = new SP_DEVICE_INTERFACE_DATA { cbSize = (uint)sizeof(SP_DEVICE_INTERFACE_DATA) };
            if (!SetupDiEnumDeviceInterfaces(devices, 0, DiskInterface, index, ref entry))
            {
                if (LastError != ERROR_NO_MORE_ITEMS)
                    error = "eject_device_unidentified";
                break;
            }
            var path = InterfacePath(devices, ref entry, out var info);
            if (path == null)
            {
                error = "eject_device_unidentified";
            }
            else if (UsbParent(info.DevInst) == parent)
            {
                var candidate = StorageOpen(path, 0);
                new Span<byte>(address, 8).Clear();
                int failure = 0;
                if (candidate == INVALID_HANDLE_VALUE)
                {
                    error = StorageError("eject_device_unidentified", LastError);
                }
                else if (!StorageControl(candidate, IOCTL_SCSI_GET_ADDRESS, address, 8, deadline, out failure))
                {
                    error = StorageError("eject_device_unidentified", failure);
                }
                else if (*(uint*)address < 8)
                {
                    error = "eject_device_unidentified";
                }
                else if (address[7] == ShareLun)
                {
                    if (disk != INVALID_HANDLE_VALUE)
                    {
                        error = "eject_device_ambiguous";
                    }
                    else
                    {
                        disk = StorageOpen(path, GENERIC_READ | GENERIC_WRITE);
                        new Span<uint>(device, 3).Clear();
                        if (disk == INVALID_HANDLE_VALUE)
                            error = StorageError("eject_device_unidentified", LastError);
                        else if (!StorageControl(disk, IOCTL_STORAGE_GET_DEVICE_NUMBER, device, 12, deadline, out failure))
                            error = StorageError("eject_device_unidentified", failure);
                        else if (device[0] == FILE_DEVICE_DISK && device[1] != uint.MaxValue)
                            number = device[1];
                        else
                            error = "eject_device_unidentified";
                    }
                }
                if (candidate != INVALID_HANDLE_VALUE)
                    CloseHandle(candidate);
            }
        }
        SetupDiDestroyDeviceInfoList(devices);
        return error ?? (disk == INVALID_HANDLE_VALUE ? "eject_device_unidentified" : null);
    }

    /// <summary>Lock every usable filesystem on the target disk before dismounting any of them.</summary>
    private static string? LockVolumes(uint number, long deadline, List<nint> volumes)
    {
        char* name = stackalloc char[260];
        var search = FindFirstVolume(name, 260);
        if (search == INVALID_HANDLE_VALUE)
            return "eject_volumes_unknown";
        string? error = null;
        int last;
        uint* device = stackalloc uint[3];
        byte* extents = stackalloc byte[32];
        do
        {
            var path = Text(name, 260);
            if (path.Length == 0 || path[^1] != '\\')
            {
                error = "eject_volumes_unknown";
                break;
            }
            path = path[..^1];
            var probe = StorageOpen(path, 0);
            if (probe == INVALID_HANDLE_VALUE)
            {
                error = StorageError("eject_volumes_unknown", LastError);
                break;
            }
            new Span<uint>(device, 3).Clear();
            bool found = StorageControl(probe, IOCTL_STORAGE_GET_DEVICE_NUMBER, device, 12, deadline, out var failure);
            CloseHandle(probe);
            if (!found)
            {
                // An empty removable-media volume has no mounted filesystem to flush.
                if (failure != ERROR_NOT_READY && failure != ERROR_NO_MEDIA_IN_DRIVE)
                    error = StorageError("eject_volumes_unknown", failure);
            }
            else if (device[0] == FILE_DEVICE_DISK && device[1] == number)
            {
                if (volumes.Count == MaxVolumes)
                {
                    error = "eject_volumes_unknown";
                    break;
                }
                var volume = StorageOpen(path, GENERIC_READ | GENERIC_WRITE);
                if (volume == INVALID_HANDLE_VALUE)
                {
                    error = StorageError("eject_volumes_unknown", LastError);
                    break;
                }
                volumes.Add(volume);
                // VOLUME_DISK_EXTENTS: NumberOfDiskExtents at 0, Extents[0].DiskNumber at 8.
                new Span<byte>(extents, 32).Clear();
                if (!StorageControl(volume, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, extents, 32, deadline, out _) ||
                    *(uint*)extents != 1 || *(uint*)(extents + 8) != number)
                {
                    error = "eject_volumes_unknown";
                    break;
                }
                // Windows flushes cached data as part of a successful exclusive volume lock.
                if (!StorageControl(volume, FSCTL_LOCK_VOLUME, null, 0, deadline, out failure))
                {
                    error = StorageError("eject_busy", failure);
                    break;
                }
            }
        } while (error == null && FindNextVolume(search, name, 260));
        last = LastError;
        if (error == null && (last != ERROR_NO_MORE_FILES || volumes.Count == 0))
            error = "eject_volumes_unknown";
        FindVolumeClose(search);
        return error;
    }

    /// <summary>Flush, dismount, and eject only the uniquely matched LUN 2.</summary>
    public static string? Eject(uint parent, long deadline)
    {
        nint disk = INVALID_HANDLE_VALUE;
        uint number = uint.MaxValue;
        var volumes = new List<nint>();
        var error = OpenShare(parent, deadline, ref disk, ref number);
        if (error == null)
            error = LockVolumes(number, deadline, volumes);
        for (int i = 0; error == null && i < volumes.Count; ++i)
            if (!StorageControl(volumes[i], FSCTL_DISMOUNT_VOLUME, null, 0, deadline, out var failure))
                error = StorageError("eject_dismount_failed", failure);
        if (error == null && !StorageControl(disk, IOCTL_STORAGE_EJECT_MEDIA, null, 0, deadline, out var ejectFailure))
            error = StorageError("eject_rejected", ejectFailure);
        foreach (var volume in volumes)
            CloseHandle(volume);
        if (disk != INVALID_HANDLE_VALUE)
            CloseHandle(disk);
        return error;
    }
}
