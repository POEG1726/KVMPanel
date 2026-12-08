// Port of usb_open, report, read_start and usb_close in pc-telemetry usb.c: the KVMPanel vendor HID collection.

using System.Runtime.InteropServices;
using static KVMPanel.Host.Core.Usb.UsbNative;

namespace KVMPanel.Host.Core.Usb;

/// <summary>One open KVMPanel HID collection; tests substitute a simulated board.</summary>
internal interface IHidDevice : IDisposable
{
    /// <summary>The physical USB composite parent (DEVINST), 0 when unknown.</summary>
    uint Parent { get; }
    /// <summary>Signaled while an input report is ready; null without the agent's input reports.</summary>
    WaitHandle? Input { get; }
    /// <summary>HidD_SetOutputReport of one 64-byte report.</summary>
    bool Write(ReadOnlySpan<byte> report);
    /// <summary>Complete the signaled read into packet (zeros unless 64 bytes) and re-arm; false when lost.</summary>
    bool Read(Span<byte> packet);
}

internal sealed unsafe class HidDevice : IHidDevice
{
    private const int ReportSize = HostAgent.ReportSize;

    private nint handle;
    private nint input = INVALID_HANDLE_VALUE;
    private ManualResetEvent? complete;
    private NativeOverlapped* read;
    private byte* buffer;
    private bool armed;

    public uint Parent { get; private set; }
    public WaitHandle? Input => complete;

    private HidDevice(nint handle) => this.handle = handle;

    /// <summary>Match the vendor collection only, including on composite gadgets with a mouse.</summary>
    private static bool IsKvmPanel(nint handle, out bool agent)
    {
        agent = false;
        var attributes = new HIDD_ATTRIBUTES { Size = (uint)sizeof(HIDD_ATTRIBUTES) };
        char* product = stackalloc char[64];
        if (!HidD_GetAttributes(handle, ref attributes) ||
            attributes.VendorID != 0x1d6b || attributes.ProductID != 0x0104 ||
            !HidD_GetProductString(handle, product, 128) || Text(product, 64) != "KVMPanel" ||
            !HidD_GetPreparsedData(handle, out var data))
            return false;
        int status = HidP_GetCaps(data, out var caps);
        HidD_FreePreparsedData(data);
        if (status != HIDP_STATUS_SUCCESS || caps.UsagePage != 0xff00 || caps.Usage != 1 ||
            caps.OutputReportByteLength != ReportSize)
            return false;
        agent = caps.InputReportByteLength == ReportSize;
        return true;
    }

    /// <summary>Keep one overlapped input read armed, including while sending telemetry through EP0.</summary>
    private bool ReadStart()
    {
        complete!.Reset();
        *read = default;
        read->EventHandle = complete.SafeWaitHandle.DangerousGetHandle();
        armed = ReadFile(input, buffer, ReportSize, null, read) || LastError == ERROR_IO_PENDING;
        return armed;
    }

    /// <summary>Discover the KVMPanel HID collection.</summary>
    public static IHidDevice? Open()
    {
        HidD_GetHidGuid(out var guid);
        var devices = SetupDiGetClassDevs(&guid, null, 0, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (devices == INVALID_HANDLE_VALUE)
            return null;
        HidDevice? usb = null;
        try
        {
            for (uint i = 0; ; ++i)
            {
                var info = new SP_DEVICE_INTERFACE_DATA { cbSize = (uint)sizeof(SP_DEVICE_INTERFACE_DATA) };
                if (!SetupDiEnumDeviceInterfaces(devices, 0, guid, i, ref info))
                    break;
                var path = InterfacePath(devices, ref info, out var device);
                if (path == null)
                    continue;
                var handle = CreateFile(path, GENERIC_WRITE, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
                if (handle != INVALID_HANDLE_VALUE && IsKvmPanel(handle, out var agent))
                {
                    usb = new HidDevice(handle);
                    if (agent)
                        usb.OpenInput(path, device.DevInst);
                    break;
                }
                if (handle != INVALID_HANDLE_VALUE)
                    CloseHandle(handle);
            }
        }
        finally
        {
            SetupDiDestroyDeviceInfoList(devices);
        }
        return usb;
    }

    private void OpenInput(string path, uint device)
    {
        Parent = HostEject.UsbParent(device);
        input = CreateFile(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED, 0);
        if (input == INVALID_HANDLE_VALUE)
            return;
        complete = new ManualResetEvent(false);
        read = (NativeOverlapped*)NativeMemory.AllocZeroed((nuint)sizeof(NativeOverlapped));
        buffer = (byte*)NativeMemory.AllocZeroed(ReportSize);
        if (!ReadStart())
        {
            CloseHandle(input);
            input = INVALID_HANDLE_VALUE;
            ReleaseInput();
        }
    }

    private void ReleaseInput()
    {
        complete?.Dispose();
        complete = null;
        if (read != null)
            NativeMemory.Free(read);
        if (buffer != null)
            NativeMemory.Free(buffer);
        read = null;
        buffer = null;
    }

    public bool Write(ReadOnlySpan<byte> report)
    {
        fixed (byte* packet = report)
            return HidD_SetOutputReport(handle, packet, (uint)report.Length);
    }

    public bool Read(Span<byte> packet)
    {
        bool done = GetOverlappedResult(input, read, out var bytes, false);
        int failure = done ? ERROR_SUCCESS : LastError;
        if (failure != ERROR_IO_INCOMPLETE)
            armed = false;
        if (!done)
            return false;
        packet.Clear();
        if (bytes == ReportSize)
            new ReadOnlySpan<byte>(buffer, ReportSize).CopyTo(packet);
        return ReadStart();
    }

    public void Dispose()
    {
        if (input != INVALID_HANDLE_VALUE)
        {
            if (armed)
            {
                CancelIoEx(input, read);
                GetOverlappedResult(input, read, out _, true);
            }
            CloseHandle(input);
            input = INVALID_HANDLE_VALUE;
            ReleaseInput();
        }
        if (handle != INVALID_HANDLE_VALUE)
            CloseHandle(handle);
        handle = INVALID_HANDLE_VALUE;
    }
}
