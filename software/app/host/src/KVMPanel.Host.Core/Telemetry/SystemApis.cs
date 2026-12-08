// PDH, IP Helper and WLAN declarations used by sources.c and applications.c.

using System.Runtime.InteropServices;

namespace KVMPanel.Host.Core.Telemetry;

internal static unsafe partial class Pdh
{
    public const uint FormatDouble = 0x00000200;
    public const uint MoreData = 0x800007D2, CStatusNoInstance = 0x800007D1;
    public const uint CStatusValidData = 0, CStatusNewData = 1;

    [StructLayout(LayoutKind.Sequential)]
    public struct Value
    {
        public uint CStatus;
        public double DoubleValue;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct Item
    {
        public char* Name;
        public Value FmtValue;
    }

    public static bool Valid(in Value value) => value.CStatus == CStatusValidData || value.CStatus == CStatusNewData;

    [LibraryImport("pdh.dll", EntryPoint = "PdhOpenQueryW")]
    public static partial uint OpenQuery(char* source, nint userData, out nint query);

    [LibraryImport("pdh.dll", EntryPoint = "PdhAddEnglishCounterW", StringMarshalling = StringMarshalling.Utf16)]
    public static partial uint AddEnglishCounter(nint query, string path, nint userData, out nint counter);

    [LibraryImport("pdh.dll", EntryPoint = "PdhCollectQueryData")]
    public static partial uint CollectQueryData(nint query);

    [LibraryImport("pdh.dll", EntryPoint = "PdhGetFormattedCounterArrayW")]
    public static partial uint GetFormattedCounterArray(nint counter, uint format, ref uint bufferSize, out uint count, void* buffer);

    [LibraryImport("pdh.dll", EntryPoint = "PdhGetFormattedCounterValue")]
    public static partial uint GetFormattedCounterValue(nint counter, uint format, uint* type, out Value value);

    [LibraryImport("pdh.dll", EntryPoint = "PdhCloseQuery")]
    public static partial uint CloseQuery(nint query);

    /// <summary>A reusable counter-array buffer, grown on PDH_MORE_DATA up to <paramref name="limit"/> bytes.</summary>
    public sealed class ArrayBuffer(uint limit) : IDisposable
    {
        private void* data;
        private uint capacity;

        /// <summary>Read the formatted items of <paramref name="counter"/>; false when PDH fails.</summary>
        public bool Read(nint counter, out ReadOnlySpan<Item> items, bool requireBytes = false)
        {
            items = [];
            uint needed = capacity;
            uint status = GetFormattedCounterArray(counter, FormatDouble, ref needed, out uint count, data);
            if (status == MoreData && (!requireBytes || needed != 0) && needed <= limit)
            {
                var grown = NativeMemory.Realloc(data, needed);
                if (grown == null)
                    return false;
                data = grown;
                capacity = needed;
                status = GetFormattedCounterArray(counter, FormatDouble, ref needed, out count, data);
            }
            if (status != 0)
                return false;
            items = new ReadOnlySpan<Item>(data, (int)count);
            return true;
        }

        public void Dispose()
        {
            NativeMemory.Free(data);
            data = null;
            capacity = 0;
        }
    }
}

internal static unsafe partial class IpHelper
{
    public const uint SoftwareLoopback = 24, Ieee80211 = 71;
    public const int OperStatusUp = 1;

    [StructLayout(LayoutKind.Sequential)]
    public struct Row
    {
        public ulong InterfaceLuid;
        public uint InterfaceIndex;
        public Guid InterfaceGuid;
        public fixed char Alias[257];
        public fixed char Description[257];
        public uint PhysicalAddressLength;
        public fixed byte PhysicalAddress[32];
        public fixed byte PermanentPhysicalAddress[32];
        public uint Mtu;
        public uint Type;
        public int TunnelType, MediaType, PhysicalMediumType, AccessType, DirectionType;
        /// <summary>Bit 0: HardwareInterface.</summary>
        public byte InterfaceAndOperStatusFlags;
        public int OperStatus, AdminStatus, MediaConnectState;
        public Guid NetworkGuid;
        public int ConnectionType;
        public ulong TransmitLinkSpeed, ReceiveLinkSpeed;
        public ulong InOctets, InUcastPkts, InNUcastPkts, InDiscards, InErrors, InUnknownProtos,
                     InUcastOctets, InMulticastOctets, InBroadcastOctets;
        public ulong OutOctets, OutUcastPkts, OutNUcastPkts, OutDiscards, OutErrors,
                     OutUcastOctets, OutMulticastOctets, OutBroadcastOctets, OutQLen;
    }

    /// <summary>MIB_IF_TABLE2: NumEntries then the 8-byte aligned rows.</summary>
    public const int TableRowsOffset = 8;

    [LibraryImport("iphlpapi.dll")]
    public static partial uint GetIfTable2(out byte* table);

    [LibraryImport("iphlpapi.dll")]
    public static partial void FreeMibTable(void* table);
}

internal static unsafe partial class Wlan
{
    public const int CurrentConnection = 7;
    /// <summary>sizeof(WLAN_CONNECTION_ATTRIBUTES) and the offset of wlanAssociationAttributes.wlanSignalQuality.</summary>
    public const uint ConnectionSize = 604, SignalQualityOffset = 576;

    [LibraryImport("wlanapi.dll", EntryPoint = "WlanOpenHandle")]
    public static partial uint OpenHandle(uint clientVersion, nint reserved, out uint negotiated, out nint handle);

    [LibraryImport("wlanapi.dll", EntryPoint = "WlanQueryInterface")]
    public static partial uint QueryInterface(nint handle, Guid* guid, int opcode, nint reserved,
                                              out uint size, out void* data, nint valueType);

    [LibraryImport("wlanapi.dll", EntryPoint = "WlanFreeMemory")]
    public static partial void FreeMemory(void* memory);

    [LibraryImport("wlanapi.dll", EntryPoint = "WlanCloseHandle")]
    public static partial uint CloseHandle(nint handle, nint reserved);
}
