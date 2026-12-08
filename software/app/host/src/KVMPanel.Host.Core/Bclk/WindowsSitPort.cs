// Port of pc-telemetry sit_bclk_win.c / sit_bclk_win.h and bclk.c's bclk_open_inpout.

namespace KVMPanel.Host.Core.Bclk;

public static unsafe class WindowsSitPort
{
    private const uint RsmbSignature = 0x52534d42, SmbiosHeader = 8, SmbiosLimit = 1024 * 1024;

    /// <summary>sit_windows_board: read only the Windows-cached firmware table.</summary>
    public static bool Board()
    {
        uint size = BclkNative.GetSystemFirmwareTable(RsmbSignature, 0, null, 0);
        if (size <= SmbiosHeader || size > SmbiosLimit)
            return false;
        var buffer = new byte[size];
        fixed (byte* data = buffer)
        {
            if (BclkNative.GetSystemFirmwareTable(RsmbSignature, 0, data, size) != size)
                return false;
        }
        uint length = BitConverter.ToUInt32(buffer, 4);
        return length == size - SmbiosHeader && SitBclk.SmbiosMatches(buffer.AsSpan((int)SmbiosHeader, (int)length));
    }

    /// <summary>sit_windows_open: open existing providers. Call only on the worker thread.
    /// Returns null for an unsupported board; throws <see cref="SitPortOpenException"/> for mutex or provider errors.</summary>
    public static ISitPort? Open(bool supported, CancellationToken cancel)
    {
        if (!supported)
            return null;
        var port = new Port(cancel);
        string[] names = [@"Global\Access_ISABUS.HTP.Method", @"Global\Access_SMBUS.HTP.Method", @"Global\Access_EC"];
        for (int i = 0; i < names.Length; ++i)
        {
            port.Locks[i] = BclkNative.CreateMutexEx(0, names[i], 0, BclkNative.Synchronize | BclkNative.MutexModifyState);
            if (port.Locks[i] == 0)
            {
                port.Dispose();
                throw new SitPortOpenException(SitError.Locked);
            }
        }

        port.Lpc = PawnModule.Open("LpcIO.bin", out _);
        ulong slot = 1; // SIO configuration registers at 4E/4F.
        if (port.Lpc is null || !port.Lpc.Execute("ioctl_select_slot", new ReadOnlySpan<ulong>(in slot), []))
        {
            port.Dispose();
            throw new SitPortOpenException(SitError.Io);
        }

        // Official LpcIO limits access to SIO and discovered BARs; RTC is outside those ranges.
        port.InpOut = OpenInpOut();
        if (port.InpOut != 0)
        {
            var available = (delegate* unmanaged<int>)BclkNative.GetProcAddress(port.InpOut, "IsInpOutDriverOpen");
            if (available != null && available() != 0)
            {
                port.RtcIn = (delegate* unmanaged<ushort, byte>)BclkNative.GetProcAddress(port.InpOut, "DlPortReadPortUchar");
                port.RtcOut = (delegate* unmanaged<ushort, byte, void>)BclkNative.GetProcAddress(port.InpOut, "DlPortWritePortUchar");
                port.ReadPhys = (delegate* unmanaged<byte*, uint*, int>)BclkNative.GetProcAddress(port.InpOut, "GetPhysLong");
            }
        }
        return port;
    }

    /// <summary>bclk_open_inpout: open the existing optional InpOut provider only when its device is already available.</summary>
    internal static nint OpenInpOut()
    {
        var path = BclkNative.BesideExecutable("InpOutx64.dll");
        if (path is null)
            return 0;
        if (BclkNative.GetModuleHandleEx(0, path, out var loaded))
            return loaded; // The SiTime RTC reader may already hold the device through this DLL.
        if (!File.Exists(path))
            return 0;

        // The vendor DLL may try to install its driver if the device is unavailable.
        nint device = BclkNative.CreateFile(@"\\.\inpoutx64", BclkNative.GenericRead | BclkNative.GenericWrite, 0, 0,
                                            BclkNative.OpenExisting, BclkNative.FileAttributeNormal, 0);
        if (device == -1)
            return 0;
        BclkNative.CloseHandle(device);
        return BclkNative.LoadLibraryEx(path, 0, BclkNative.LoadLibrarySearchSystem32 | BclkNative.LoadLibrarySearchDllLoadDir);
    }

    private sealed class Port(CancellationToken cancel) : ISitPort
    {
        public readonly nint[] Locks = new nint[3];
        public PawnModule? Lpc;
        public nint InpOut;
        public delegate* unmanaged<ushort, byte> RtcIn;
        public delegate* unmanaged<ushort, byte, void> RtcOut;
        public delegate* unmanaged<byte*, uint*, int> ReadPhys;

        public void Unlock()
        {
            for (int i = Locks.Length; i != 0; --i)
                BclkNative.ReleaseMutex(Locks[i - 1]);
        }

        /// <summary>Acquire the complete mutex set without holding one bus while waiting for another.</summary>
        public bool Lock(uint timeoutMs)
        {
            uint result;
            fixed (nint* handles = Locks)
                result = BclkNative.WaitForMultipleObjects((uint)Locks.Length, handles, true, timeoutMs);
            if (result >= BclkNative.WaitAbandoned0 && result < BclkNative.WaitAbandoned0 + (uint)Locks.Length)
                Unlock();
            return result == BclkNative.WaitObject0;
        }

        /// <summary>Only the alternate RTC index/data pair is accessed through the existing InpOut provider.</summary>
        public bool Read(ushort port, out byte value)
        {
            value = 0;
            if (port == 0x73)
            {
                if (RtcIn == null)
                    return false;
                value = RtcIn(port);
                return true;
            }
            Span<ulong> data = stackalloc ulong[1];
            ulong argument = port;
            if (Lpc is null || !Lpc.Execute("ioctl_pio_inb", new ReadOnlySpan<ulong>(in argument), data) || data[0] > 0xff)
                return false;
            value = (byte)data[0];
            return true;
        }

        public bool Write(ushort port, byte value)
        {
            if (port == 0x72)
            {
                if (RtcOut == null || value != 0xca)
                    return false;
                RtcOut(port, value);
                return true;
            }
            if (port == 0x73)
                return false; // CMOS data stays read-only.
            ReadOnlySpan<ulong> arguments = [port, value];
            return Lpc is not null && Lpc.Execute("ioctl_pio_outb", arguments, []);
        }

        public bool PrepareEc() => Lpc is not null && Lpc.Execute("ioctl_find_bars", [], []);

        /// <summary>Confirm eCLK1 routing independently of the CMOS byte returned by the legacy RTC API.</summary>
        public bool CpuRoute()
        {
            uint value;
            return ReadPhys != null && ReadPhys((byte*)0xfed80eacu, &value) != 0 &&
                   (value & 0x00f00003u) == 0x00a00001u;
        }

        public void Delay(uint milliseconds) => Thread.Sleep((int)milliseconds);

        public bool Cancelled() => cancel.IsCancellationRequested;

        /// <summary>sit_windows_close: release module and synchronization handles after transactions have ended.</summary>
        public void Dispose()
        {
            Lpc?.Dispose();
            Lpc = null;
            if (InpOut != 0)
                BclkNative.FreeLibrary(InpOut);
            InpOut = 0;
            RtcIn = null;
            RtcOut = null;
            ReadPhys = null;
            for (int i = 0; i < Locks.Length; ++i)
            {
                if (Locks[i] != 0)
                    BclkNative.CloseHandle(Locks[i]);
                Locks[i] = 0;
            }
        }
    }
}
