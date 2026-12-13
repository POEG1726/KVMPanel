// Port of the WinUSB and device topology parts of pc-telemetry usb_update.c.

using System.Runtime.InteropServices;
using static KVMPanel.Host.Core.Usb.UsbNative;

namespace KVMPanel.Host.Core.Usb;

internal sealed unsafe class WinUsbPort : IBulkPort
{
    private const int LocationChars = 512;
    private static readonly Guid MaintenanceGuid = new("4f9b0c8d-31e4-4af6-8b32-1be341cf3f7e");
    private const string NormalId = "USB\\VID_1D6B&PID_0104\\", MaintenanceId = "USB\\VID_1D6B&PID_0105\\";
    // DEVPKEY_Device_LocationPaths
    private static readonly DEVPROPKEY LocationPaths =
        new() { fmtid = new Guid("a45c254e-df1c-4efd-8020-67d146a850e0"), pid = 37 };
    private const uint DEVPROP_TYPE_STRING_LIST = 0x2012;

    /// <summary>A physical USB topology path that stays stable across a PID change.</summary>
    public string? Location(uint device)
    {
        if (device == 0)
            return null;
        var path = new char[LocationChars];
        uint size = LocationChars * 2;
        fixed (char* buffer = path)
        {
            if (CM_Get_DevNode_Property(device, LocationPaths, out var kind, buffer, ref size, 0) != CR_SUCCESS ||
                kind != DEVPROP_TYPE_STRING_LIST || size < 4)
                return null;
            path[LocationChars - 1] = '\0';
            var text = Text(buffer, LocationChars);
            return text.Length > 0 ? text : null;
        }
    }

    /// <summary>Match the physical parent and the saved topology across the temporary PID change.</summary>
    private bool AtLocation(uint device, string prefix, string location)
    {
        for (int depth = 0; device != 0 && depth < 8; ++depth)
        {
            var id = DeviceId(device);
            if (id == null)
                return false;
            if (id.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
                return Location(device) is { } current && string.Equals(current, location, StringComparison.OrdinalIgnoreCase);
            if (CM_Get_Parent(out var parent, device, 0) != CR_SUCCESS)
                return false;
            device = parent;
        }
        return false;
    }

    public bool NormalPresent(string location)
    {
        var devices = SetupDiGetClassDevs(null, "USB", 0, DIGCF_PRESENT | DIGCF_ALLCLASSES);
        if (devices == INVALID_HANDLE_VALUE)
            return false;
        bool restored = false;
        for (uint i = 0; ; ++i)
        {
            var device = new SP_DEVINFO_DATA { cbSize = (uint)sizeof(SP_DEVINFO_DATA) };
            if (!SetupDiEnumDeviceInfo(devices, i, ref device))
                break;
            if (AtLocation(device.DevInst, NormalId, location))
            {
                restored = true;
                break;
            }
        }
        SetupDiDestroyDeviceInfoList(devices);
        return restored;
    }

    public IBulkTransfer? Open(string location, WaitHandle cancel, ref bool seen, UpdateResult result)
    {
        long deadline = Environment.TickCount64 + UsbUpdate.BulkDiscoveryMs;
        while (Environment.TickCount64 < deadline && !cancel.WaitOne(0))
        {
            var guid = MaintenanceGuid;
            var devices = SetupDiGetClassDevs(&guid, null, 0, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
            bool incompatible = false;
            if (devices != INVALID_HANDLE_VALUE)
            {
                for (uint i = 0; ; ++i)
                {
                    var info = new SP_DEVICE_INTERFACE_DATA { cbSize = (uint)sizeof(SP_DEVICE_INTERFACE_DATA) };
                    if (!SetupDiEnumDeviceInterfaces(devices, 0, MaintenanceGuid, i, ref info))
                        break;
                    var path = InterfacePath(devices, ref info, out var device);
                    if (path == null)
                        continue;
                    var usb = new WinUsbTransfer(cancel);
                    if (AtLocation(device.DevInst, MaintenanceId, location))
                    {
                        seen = true;
                        usb.Device = CreateFile(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                                0, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, 0);
                    }
                    if (usb.Device != INVALID_HANDLE_VALUE && WinUsb_Initialize(usb.Device, out var handle))
                    {
                        usb.Handle = handle;
                        if (usb.Pipes(ref incompatible, result))
                        {
                            SetupDiDestroyDeviceInfoList(devices);
                            return usb;
                        }
                    }
                    usb.Dispose();
                    if (incompatible)
                        break;
                }
                SetupDiDestroyDeviceInfoList(devices);
            }
            if (incompatible)
                return null;
            cancel.WaitOne(200);
        }
        if (cancel.WaitOne(0))
            UsbUpdate.FailCancelled(result);
        else
            UsbUpdate.Fail(result, "WinUSB update interface of this KVMPanel not found. Check the Download/COMM data connection.");
        return null;
    }
}

internal sealed unsafe class WinUsbTransfer(WaitHandle cancel) : IBulkTransfer
{
    private const uint DEVICE_SPEED = 1, SHORT_PACKET_TERMINATE = 1;
    private const byte FullSpeed = 1, HighSpeed = 3;
    private const int UsbdPipeTypeBulk = 2;

    private readonly ManualResetEvent completion = new(false);
    private byte input, output;

    public nint Device { get; set; } = INVALID_HANDLE_VALUE;
    public nint Handle { get; set; }

    /// <summary>Require a USB 2.0 high-speed vendor interface with one 512-byte bulk pipe each way.</summary>
    public bool Pipes(ref bool incompatible, UpdateResult result)
    {
        byte speed = 0;
        uint length = 1;
        if (!WinUsb_QueryDeviceInformation(Handle, DEVICE_SPEED, ref length, &speed) ||
            !WinUsb_QueryInterfaceSettings(Handle, 0, out var descriptor))
            return false;
        incompatible = true;
        if (descriptor.bInterfaceClass != 0xff || descriptor.bNumEndpoints != 2)
            return UsbUpdate.Fail(result, "Unexpected descriptors on the WinUSB update interface.");
        int inputPacket = 0, outputPacket = 0;
        for (byte i = 0; i < descriptor.bNumEndpoints; ++i)
        {
            if (!WinUsb_QueryPipe(Handle, 0, i, out var pipe) || pipe.PipeType != UsbdPipeTypeBulk)
                return UsbUpdate.Fail(result, "The WinUSB update interface lacks the expected Bulk endpoints.");
            if ((pipe.PipeId & 0x80) != 0)
            {
                input = pipe.PipeId;
                inputPacket = pipe.MaximumPacketSize;
            }
            else
            {
                output = pipe.PipeId;
                outputPacket = pipe.MaximumPacketSize;
            }
        }
        if (speed != HighSpeed || inputPacket != UsbUpdate.BulkPacket || outputPacket != UsbUpdate.BulkPacket)
        {
            var name = speed == FullSpeed ? "Full-Speed" : speed == HighSpeed ? "High-Speed" : "unknown USB speed";
            return UsbUpdate.Fail(result,
                $"Link is {name} with Bulk IN/OUT max packets {inputPacket}/{outputPacket} bytes. Updates need High-Speed and 512/512 bytes.");
        }
        // Every OUT record is already packet-aligned and must not gain a zero-length packet.
        byte terminate = 0;
        if (!WinUsb_SetPipePolicy(Handle, output, SHORT_PACKET_TERMINATE, 1, &terminate))
            return UsbUpdate.FailWindows(result, "Cannot set the WinUSB Bulk OUT policy", LastError);
        incompatible = false;
        return true;
    }

    /// <summary>Complete or cancel each overlapped request before reusing its buffers.</summary>
    public int Transfer(bool sending, Span<byte> bytes, out int done, int timeout)
    {
        done = 0;
        completion.Reset();
        var operation = (NativeOverlapped*)NativeMemory.AllocZeroed((nuint)sizeof(NativeOverlapped));
        var buffer = (byte*)NativeMemory.AllocZeroed((nuint)Math.Max(bytes.Length, 1));
        try
        {
            operation->EventHandle = completion.SafeWaitHandle.DangerousGetHandle();
            if (sending)
                bytes.CopyTo(new Span<byte>(buffer, bytes.Length));
            bool started = sending
                ? WinUsb_WritePipe(Handle, output, buffer, (uint)bytes.Length, null, operation)
                : WinUsb_ReadPipe(Handle, input, buffer, (uint)bytes.Length, null, operation);
            int error;
            uint count;
            if (started)
            {
                error = WinUsb_GetOverlappedResult(Handle, operation, out count, false) ? ERROR_SUCCESS : LastError;
            }
            else
            {
                error = LastError;
                if (error != ERROR_IO_PENDING)
                    return error;
                int waited = WaitHandle.WaitAny([cancel, completion], timeout);
                if (waited == 1)
                {
                    error = WinUsb_GetOverlappedResult(Handle, operation, out count, false) ? ERROR_SUCCESS : LastError;
                }
                else
                {
                    CancelIoEx(Device, operation);
                    WinUsb_GetOverlappedResult(Handle, operation, out count, true);
                    done = (int)count;
                    return waited == 0 ? ERROR_OPERATION_ABORTED : ERROR_TIMEOUT;
                }
            }
            done = (int)count;
            if (!sending && error == ERROR_SUCCESS)
                new ReadOnlySpan<byte>(buffer, bytes.Length).CopyTo(bytes);
            return error;
        }
        finally
        {
            new Span<byte>(buffer, Math.Max(bytes.Length, 1)).Clear();
            NativeMemory.Free(buffer);
            NativeMemory.Free(operation);
        }
    }

    public void Dispose()
    {
        if (Handle != 0)
            WinUsb_Free(Handle);
        if (Device != INVALID_HANDLE_VALUE)
            CloseHandle(Device);
        Handle = 0;
        Device = INVALID_HANDLE_VALUE;
        completion.Dispose();
    }
}
