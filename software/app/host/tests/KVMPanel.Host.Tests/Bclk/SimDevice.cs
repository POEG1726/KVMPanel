// Port of the simulated Device in pc-telemetry sit_bclk_test.c: Super I/O, RTC CMOS, NCT6687D EC and SiTime chip.

using KVMPanel.Host.Core.Bclk;

namespace KVMPanel.Host.Tests.Bclk;

internal readonly record struct Packet(byte Protocol, byte Command, byte Value);

internal readonly record struct Operation(ushort Address, bool Write, byte Value);

internal class SimDevice : ISitPort
{
    /// <summary>C's trace[1024] and calls[320]; controller tests raise them for long ramps.</summary>
    public int TraceLimit = 1024, CallLimit = 320;

    public byte Index, LogicalHigh, LogicalLow, CmosIndex, Cmos, EcBank, EcIndex;
    public readonly byte[] Ec = new byte[256], Chip = new byte[256], Regs = new byte[8], RegValues = new byte[8];
    public uint RegCount, Pending, Opens, LockAttempts, LockTimeout, DelayCount;
    public uint Commits, CorruptCommit, FailCommit, CancelCommit, RejectLock, InjectStatus;
    public uint InjectTrigger, Accesses;
    public byte SelectOnRamp;
    public bool Held, Invalid, Sio, RtcRoute, EcBusy, NeverComplete, RampWait, IgnoreCpuSelect;
    public readonly List<Packet> Trace = [];
    public readonly List<Operation> Calls = [];
    public bool Disposed;

    public SimDevice() => Init();

    public int Packets => Trace.Count;
    public int Operations => Calls.Count;

    /// <summary>init(): a supported board at 100 MHz with SiTime ID 55 91.</summary>
    public void Init()
    {
        Index = LogicalHigh = LogicalLow = CmosIndex = EcIndex = 0;
        EcBank = 0xff;
        Cmos = 0x18;
        RtcRoute = true;
        Array.Clear(Ec);
        Array.Clear(Chip);
        Array.Clear(Regs);
        Array.Clear(RegValues);
        RegCount = Pending = Opens = LockAttempts = LockTimeout = DelayCount = 0;
        Commits = CorruptCommit = FailCommit = CancelCommit = RejectLock = InjectStatus = InjectTrigger = Accesses = 0;
        SelectOnRamp = 0;
        Held = Invalid = Sio = EcBusy = NeverComplete = RampWait = IgnoreCpuSelect = false;
        Trace.Clear();
        Calls.Clear();
        Chip[8] = 0x55;
        Chip[9] = 0x91;
        Chip[0x20] = 0xfd;
        Chip[0x23] = 0x04;
        Chip[0x1e] = 0x32;
    }

    public bool Lock(uint timeoutMs)
    {
        if (Held)
            Invalid = true;
        LockTimeout = timeoutMs;
        return Held = ++LockAttempts != RejectLock;
    }

    public void Unlock()
    {
        if (!Held || EcBank != 0xff || Sio)
            Invalid = true;
        Held = false;
    }

    public bool PrepareEc() => Held && Sio;

    public virtual void Delay(uint milliseconds)
    {
        if (milliseconds == 50)
            ++DelayCount;
        if (milliseconds == 25)
        {
            RampWait = true;
            if (SelectOnRamp != 0)
                Chip[0x20] = SelectOnRamp;
        }
    }

    public bool CpuRoute() => Held && RtcRoute;

    public bool Cancelled() => RampWait && CancelCommit != 0 && Commits >= CancelCommit;

    public bool Read(ushort port, out byte value)
    {
        value = 0;
        ++Accesses;
        if (!Held)
            return !(Invalid = true);
        switch (port)
        {
            case 0x4f:
                if (!Sio)
                    return false;
                switch (Index)
                {
                    case 0x20: value = 0xd5; break;
                    case 0x21: value = 0x92; break;
                    case 0xec: value = 0x01; break;
                    case 0x60: value = 0x0a; break;
                    case 0x61: value = 0x20; break;
                    default: return false;
                }
                break;
            case 0x73:
                if (CmosIndex != 0xca)
                    return false;
                value = Cmos;
                break;
            case 0xa24: value = EcBank; break;
            case 0xa25: value = EcIndex; break;
            case 0xa26:
                if (EcBank != 4)
                    return false;
                if (EcIndex == 0x60)
                {
                    if (RegCount == 0 && Pending != 0 && !NeverComplete && --Pending == 0)
                        Ec[0x60] &= unchecked((byte)~0xc0);
                    if (EcBusy)
                    {
                        value = 0x40;
                        break;
                    }
                }
                value = Ec[EcIndex];
                break;
            default: return false;
        }
        return true;
    }

    /// <summary>Validate the complete EC programming sequence at the instant 60.START is written.</summary>
    private bool Trigger(byte control)
    {
        byte protocol = Ec[0x63], command = Ec[0x66];
        bool read = protocol == 0x82;
        byte[] expected = [0x60, 0x60, 0x63, 0x65, 0x66, read ? (byte)0x60 : (byte)0x70];
        if ((!read && protocol != 2) || RegCount != expected.Length ||
            !expected.AsSpan().SequenceEqual(Regs.AsSpan(0, expected.Length)) ||
            (RegValues[0] & ~0x08) != 0x40 || RegValues[1] != 0x40 ||
            Ec[0x65] != 0xd2 || control != (read ? 0xc8 : 0xc0) ||
            (read && (command != 0xd2 || RegValues[5] != 0x48)) ||
            Trace.Count >= TraceLimit)
            return !(Invalid = true);
        RegCount = 0;
        Pending = 2;
        byte value = Ec[0x70];
        Trace.Add(new Packet(protocol, command, read ? (byte)0 : value));
        Ec[3] = InjectStatus != 0 && (InjectTrigger == 0 || InjectTrigger == Trace.Count) ? (byte)InjectStatus : (byte)0;
        if (Ec[3] != 0)
            return true;
        switch (command)
        {
            case 0xd0: LogicalHigh = value; break;
            case 0xd1: LogicalLow = value; break;
            case 0xd2:
            {
                byte address = LogicalLow;
                if (LogicalHigh != 0 || Calls.Count >= CallLimit)
                    return false;
                Calls.Add(new Operation(address, !read, read ? Chip[address] : value));
                if (read)
                {
                    Ec[0xb0] = Chip[address];
                }
                else if (address != 0x20 || value != 0x7d || !IgnoreCpuSelect)
                {
                    if (address >= 0x1b && address <= 0x1e && (Chip[0x20] & 0x40) == 0)
                        return !(Invalid = true);
                    Chip[address] = value;
                }
                if (!read && address == 0x23 && (value & 0x10) != 0)
                {
                    ++Commits;
                    if (Commits == CorruptCommit)
                        Chip[0x1b] ^= 1;
                    if (Commits == FailCommit)
                        Ec[3] = 0x11;
                }
                break;
            }
            default: return false;
        }
        return true;
    }

    public bool Write(ushort port, byte value)
    {
        ++Accesses;
        if (!Held)
            return !(Invalid = true);
        switch (port)
        {
            case 0x4e:
                if (value == 0x87 && ++Opens == 2)
                    Sio = true;
                if (value == 0xaa)
                    Sio = false;
                Index = value;
                break;
            case 0x4f:
                if (!Sio || Index != 7 || value != 0x0b)
                    return false;
                break;
            case 0x72: CmosIndex = value; break;
            case 0xa24: EcBank = value; break;
            case 0xa25: EcIndex = value; break;
            case 0xa26:
                if (EcBank != 4)
                    return false;
                Ec[EcIndex] = value;
                if (EcIndex == 0x60 && (value & 0x80) != 0)
                    return Trigger(value);
                if (RegCount >= Regs.Length)
                    return false;
                Regs[RegCount] = EcIndex;
                RegValues[RegCount++] = value;
                break;
            default: return false;
        }
        return true;
    }

    public void Dispose() => Disposed = true;

    public SitClock Clock() => new(this, true);
}
