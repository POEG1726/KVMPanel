// Port of pc-telemetry sit_bclk.c / sit_bclk.h: SiTime CPU BCLK divider control over the NCT6687D EC.

namespace KVMPanel.Host.Core.Bclk;

public enum SitError
{
    Ok, Unsupported, Disabled, Locked, Io, Busy, Timeout, EcStatus, Id, Eclk, Window, Range, Verify,
    Cancelled, NotDividerMode,
}

public enum SitRecovery { NoRollback, Restored, RestoreFailed }

/// <summary>Low-level access used by <see cref="SitClock"/>; the Windows port or a simulated device.</summary>
public interface ISitPort : IDisposable
{
    bool Lock(uint timeoutMs);
    void Unlock();
    bool Read(ushort port, out byte value);
    bool Write(ushort port, byte value);
    bool PrepareEc();
    void Delay(uint milliseconds);
    bool Cancelled();
    bool CpuRoute();
}

/// <summary>Raised by an open function for provider errors other than an unsupported board.</summary>
public sealed class SitPortOpenException(SitError error) : Exception($"SiTime provider: {SitBclk.ErrorName(error)}")
{
    public SitError Error { get; } = error;
}

public struct SitStatus
{
    public bool CmosValid, Eclk1, WriteRoute, IdValid, WordValid, DividerValid;
    public byte Id0, Id1, EcStatus;
    /// <summary>Raw divider image. Only WordValid permits interpreting it as CPU BCLK.</summary>
    public uint Word;
    public SitError Error;

    internal readonly bool SameId(in SitStatus other) => Id0 == other.Id0 && Id1 == other.Id1;
}

public struct SitPolicy
{
    public bool Allowed, Ramp;
    public uint Low, High, Step, DelayMs;
}

public struct SitResult
{
    public SitError Error;
    public SitRecovery Recovery;
    public SitStatus Status;
}

/// <summary>C's SitBclk: a port plus the discovered EC BAR and last EC status.</summary>
public sealed class SitClock(ISitPort port, bool supported)
{
    public ISitPort Port { get; } = port;
    public bool Supported { get; set; } = supported;
    internal ushort Bar;
    internal byte EcStatus;

    /// <summary>Extra cancel test (the controller's cancel event and abort step), ORed with the port's.</summary>
    public Func<bool>? Abort { get; set; }
}

public static class SitBclk
{
    public const uint Min = 9500, Max = 10500, Base = 10000, Step = 10, DelayMs = 100;

    private const ushort SioIndex = 0x4e, SioData = 0x4f, RtcIndex = 0x72, RtcData = 0x73;
    private const ushort EcBank = 4, EcIndex = 5, EcData = 6;
    private const byte EcEngineBank = 4, EcControl = 0x60, EcProtocol = 0x63, EcAddress = 0x65,
        EcCommand = 0x66, EcTx = 0x70, EcRx = 0xb0, EcStatusReg = 0x03,
        EcActive = 0x40, EcStart = 0x80, EcReadMode = 0x08,
        SitAddress = 0xd2, SitHigh = 0xd0, SitLow = 0xd1, SitData = 0xd2;
    private const ushort SitFod = 0x1b, SitSelect = 0x20, SitCommit = 0x23;
    private const byte CpuSelect = 0x7d, CpuWindow = 0x40, SelectArm = 0x80, CpuApply = 0x10,
        DirectOcCpu = 0xc8, DirectOcOther = 0x88;

    private static readonly string[] Names =
    [
        "ok", "unsupported_board", "write_disabled", "mutex_unavailable", "provider_io",
        "ec_busy", "ec_timeout", "ec_status", "chip_id", "eclk1_required", "cpu_window_unavailable",
        "out_of_range", "readback_mismatch", "cancelled", "not_divider_mode",
    ];

    /// <summary>bclk_error_name: the stable identifier for a controller result.</summary>
    public static string ErrorName(SitError error) =>
        (uint)error < (uint)Names.Length ? Names[(int)error] : "unknown_error";

    /// <summary>Match the documented board and BIOS profile from SMBIOS Type 2 and Type 0.</summary>
    public static bool BoardMatches(string manufacturer, string board, string bios) =>
        (manufacturer == "Micro-Star International Co., Ltd." || manufacturer == "MSI") &&
        (board == "MS-7E92" || board == "MPG B850M EDGE TI MAX WIFI (MS-7E92)") &&
        (bios == "5.A12" || bios == "5.A.12" || bios == "E7E92AMS.5A12");

    /// <summary>The 1-based string <paramref name="index"/> in [start, end), or "".</summary>
    private static string SmbiosString(ReadOnlySpan<byte> table, int start, int end, uint index)
    {
        for (int p = start; index != 0 && p < end;)
        {
            int length = table[p..].IndexOf((byte)0);
            if (length < 0)
                length = table.Length - p;
            if (--index == 0)
                return System.Text.Encoding.Latin1.GetString(table.Slice(p, length));
            p += length + 1;
        }
        return "";
    }

    /// <summary>Validate the complete formatted structures and string sets in a raw SMBIOS table.</summary>
    public static bool SmbiosMatches(ReadOnlySpan<byte> table)
    {
        string bios = "", manufacturer = "", board = "";
        int at = 0, end = table.Length;
        bool foundBios = false, foundBoard = false;
        while (end - at >= 4)
        {
            int length = table[at + 1];
            if (length < 4 || end - at < length + 2)
                return false;
            int strings = at + length;
            int last = strings;
            while (last + 1 < end && (table[last] != 0 || table[last + 1] != 0))
                ++last;
            if (last + 1 == end)
                return false;
            if (table[at] == 0 && length >= 6)
            {
                if (foundBios)
                    return false;
                foundBios = true;
                bios = SmbiosString(table, strings, last, table[at + 5]);
            }
            else if (table[at] == 2 && length >= 6)
            {
                // Old Type 2 layouts omit Board Type. A modern non-motherboard is ignored.
                if (length < 14 || table[at + 13] == 0x0a)
                {
                    if (foundBoard)
                        return false;
                    foundBoard = true;
                    manufacturer = SmbiosString(table, strings, last, table[at + 4]);
                    board = SmbiosString(table, strings, last, table[at + 5]);
                }
            }
            if (table[at] == 127)
                return foundBios && foundBoard && BoardMatches(manufacturer, board, bios);
            at = last + 2;
        }
        return false;
    }

    /// <summary>Convert integer hundredths of MHz to the SiTime divider image.</summary>
    public static bool Encode(uint raw, out uint word)
    {
        word = 0;
        if (raw < 1954 || raw > 65535)
            return false;
        uint integer = 500000u / raw;
        ulong remainder = 5000000000000UL / raw - integer * 10000000UL;
        word = (integer << 24) | (uint)((remainder << 24) / 10000000UL);
        return true;
    }

    /// <summary>Convert a divider image to nominal MHz, or zero if invalid.</summary>
    public static double Mhz(uint word)
    {
        if ((word >> 24) == 0 || word == uint.MaxValue)
            return 0;
        double frequency = 5000.0 / (word / 16777216.0);
        // Account for quantization at the endpoints of the setter's raw format.
        return frequency >= 19.54 && frequency < 655.36 ? frequency : 0;
    }

    /// <summary>A divider image rounded to hundredths of MHz, as C's (unsigned)(sit_mhz(word) * 100 + 0.5).</summary>
    internal static uint Raw(uint word) => (uint)(Mhz(word) * 100 + 0.5);

    /// <summary>Validate the user-configurable range and ramp parameters.</summary>
    public static bool PolicyValid(in SitPolicy policy) =>
        Encode(policy.Low, out _) && Encode(policy.High, out _) &&
        policy.Low <= policy.High && policy.Step > 0 && policy.Step <= 100 && policy.DelayMs <= 60000;

    private static bool In(SitClock clock, ushort port, ref byte data)
    {
        if (!clock.Port.Read(port, out var value))
            return false;
        data = value;
        return true;
    }

    private static bool Out(SitClock clock, ushort port, byte data) => clock.Port.Write(port, data);

    private static void Pause(SitClock clock, uint ms) => clock.Port.Delay(ms);

    private static bool SioRead(SitClock clock, byte reg, ref byte value) =>
        Out(clock, SioIndex, reg) && In(clock, SioData, ref value);

    /// <summary>Discover the NCT6687D EC BAR under the ISA mutex and exit configuration mode on every path.</summary>
    private static SitError DiscoverEc(SitClock clock)
    {
        if (clock.Bar != 0)
            return SitError.Ok;
        byte id = 0, revision = 0, variant = 0, high = 0, low = 0;
        bool valid = Out(clock, SioIndex, 0x87) && Out(clock, SioIndex, 0x87) &&
                     SioRead(clock, 0x20, ref id) && SioRead(clock, 0x21, ref revision);
        if (valid && (id != 0xd5 || (revision & 0xf0) != 0x90))
            return Out(clock, SioIndex, 0xaa) ? SitError.Unsupported : SitError.Io;
        valid = valid && Out(clock, SioIndex, 0x07) && Out(clock, SioData, 0x0b) &&
                SioRead(clock, 0xec, ref variant) && (variant & 0x80) == 0;
        // The signed LPC module registers valid BARs only while Super I/O is unlocked.
        if (valid)
            valid = clock.Port.PrepareEc();
        valid = valid && Out(clock, SioIndex, 0x07) && Out(clock, SioData, 0x0b) &&
                SioRead(clock, 0x60, ref high) && SioRead(clock, 0x61, ref low);
        bool closed = Out(clock, SioIndex, 0xaa);
        if (!valid || !closed)
            return SitError.Io;
        ushort bar = (ushort)((high << 8) | low);
        if (bar < 0x100 || bar > 0xfff8 || (bar & 7) != 0 || (bar >= 0xcf8 && bar <= 0xcff))
            return SitError.Unsupported;
        clock.Bar = bar;
        return SitError.Ok;
    }

    /// <summary>Enter bank 4 only if the EC selector is free. Firmware uses FF as the idle bank.</summary>
    private static SitError EcAccess(SitClock clock, byte reg, ref byte value, bool read)
    {
        ushort bank = (ushort)(clock.Bar + EcBank);
        ushort index = (ushort)(clock.Bar + EcIndex);
        ushort data = (ushort)(clock.Bar + EcData);
        byte echo = 0;
        for (uint attempt = 0; ; ++attempt)
        {
            if (!In(clock, bank, ref echo))
                return SitError.Io;
            if (echo == 0xff)
                break;
            if (attempt == 9)
                return SitError.Busy;
            Pause(clock, 1);
        }
        bool ok = Out(clock, bank, EcEngineBank) &&
                  In(clock, bank, ref echo) && echo == EcEngineBank &&
                  Out(clock, index, reg) && In(clock, index, ref echo) && echo == reg &&
                  (read ? In(clock, data, ref value) : Out(clock, data, value));
        bool released = Out(clock, bank, 0xff);
        return ok && released ? SitError.Ok : SitError.Io;
    }

    private static SitError EcWrite(SitClock clock, byte reg, byte value) => EcAccess(clock, reg, ref value, false);

    private static SitError EcIdle(SitClock clock, ref byte control, SitError deadline)
    {
        for (uint poll = 0; poll < 20; ++poll)
        {
            var error = EcAccess(clock, EcControl, ref control, true);
            if (error != SitError.Ok)
                return error;
            if ((control & EcActive) == 0)
                return SitError.Ok;
            Pause(clock, 1);
        }
        return deadline;
    }

    /// <summary>Send one SMBus Byte Data operation through the EC bank-4 host engine.</summary>
    private static SitError EcByte(SitClock clock, byte command, ref byte value, bool read)
    {
        byte control = 0;
        var error = EcIdle(clock, ref control, SitError.Busy);
        if (error != SitError.Ok)
            return error;
        byte mode = (byte)(control & 0x37);
        error = EcWrite(clock, EcControl, (byte)((control & 0x3f) | EcActive));
        if (error == SitError.Ok)
            error = EcWrite(clock, EcControl, (byte)(mode | EcActive));
        if (error == SitError.Ok)
            error = EcWrite(clock, EcProtocol, read ? (byte)0x82 : (byte)0x02);
        if (error == SitError.Ok)
            error = EcWrite(clock, EcAddress, SitAddress);
        if (error == SitError.Ok)
            error = EcWrite(clock, EcCommand, command);
        if (error == SitError.Ok)
            error = read ? EcWrite(clock, EcControl, (byte)(mode | EcActive | EcReadMode))
                         : EcWrite(clock, EcTx, value);
        if (error == SitError.Ok)
            error = EcWrite(clock, EcControl, (byte)(mode | EcStart | EcActive | (read ? EcReadMode : 0)));
        if (error == SitError.Ok)
            error = EcIdle(clock, ref control, SitError.Timeout);
        if (error == SitError.Ok)
            error = EcAccess(clock, EcStatusReg, ref clock.EcStatus, true);
        if (error == SitError.Ok && clock.EcStatus != 0)
            error = SitError.EcStatus;
        if (error == SitError.Ok && read)
            error = EcAccess(clock, EcRx, ref value, true);
        return error;
    }

    /// <summary>Keep all three indirect SMBus operations under the caller's bus locks.</summary>
    private static SitError Logical(SitClock clock, ushort address, ref byte value, bool read)
    {
        var error = SitError.Io;
        bool timedOut = false;
        for (uint attempt = 0; attempt < 3; ++attempt)
        {
            byte high = (byte)(address >> 8), low = (byte)address;
            error = EcByte(clock, SitHigh, ref high, false);
            Pause(clock, 50);
            if (error == SitError.Ok)
            {
                error = EcByte(clock, SitLow, ref low, false);
                Pause(clock, 50);
            }
            if (error == SitError.Ok)
            {
                error = EcByte(clock, SitData, ref value, read);
                Pause(clock, 50);
                // A write whose completion is unclear may have reached the chip. Recover the image.
                if (!read)
                    return error;
            }
            if (error == SitError.Ok || error == SitError.Io)
                break;
            timedOut |= error == SitError.Timeout;
        }
        return timedOut && error == SitError.Busy ? SitError.Timeout : error;
    }

    private static SitError Rd(SitClock clock, ushort address, ref byte value) => Logical(clock, address, ref value, true);

    private static SitError Wr(SitClock clock, ushort address, byte value) => Logical(clock, address, ref value, false);

    private static SitError ReadWord(SitClock clock, out uint word)
    {
        word = 0;
        for (int i = 0; i < 4; ++i)
        {
            byte value = 0;
            var error = Rd(clock, (ushort)(SitFod + i), ref value);
            if (error != SitError.Ok)
                return error;
            word |= (uint)value << (i * 8);
        }
        return SitError.Ok;
    }

    /// <summary>CMOS CA bits 3/4 are firmware's SiTime-present and eCLK1 flags on this BIOS.</summary>
    private static SitError Identify(SitClock clock, ref SitStatus status, bool writing)
    {
        byte cmos = 0;
        status.CmosValid = Out(clock, RtcIndex, 0xca) && In(clock, RtcData, ref cmos) && cmos != 0xff;
        status.Eclk1 = status.CmosValid && (cmos & 0x10) != 0;
        status.WriteRoute = status.Eclk1 && (cmos & 0x08) != 0 && clock.Port.CpuRoute();
        if (writing && !status.WriteRoute)
            return SitError.Eclk;
        var error = DiscoverEc(clock);
        if (error == SitError.Ok)
            error = Rd(clock, 8, ref status.Id0);
        if (error == SitError.Ok)
            error = Rd(clock, 9, ref status.Id1);
        status.IdValid = error == SitError.Ok && status.Id0 != 0 && status.Id0 != 0xff &&
                         status.Id1 != 0 && status.Id1 != 0xff;
        return error != SitError.Ok ? error : status.IdValid ? SitError.Ok : SitError.Id;
    }

    /// <summary>Exact SELECT values written by the 5.A12 Direct OC setup routine.</summary>
    private static bool DirectOc(byte select) => select == DirectOcCpu || select == DirectOcOther;

    /// <summary>Keep the raw CPU divider image even when Direct OC makes CPU BCLK unknown.</summary>
    private static SitError ReadCpu(SitClock clock, ref SitStatus status)
    {
        status.WordValid = status.DividerValid = false;
        byte before = 0, after = 0;
        var error = Rd(clock, SitSelect, ref before);
        if (error != SitError.Ok)
            return error;
        if (before == 0xff || (before & CpuWindow) == 0)
            return DirectOc(before) ? SitError.NotDividerMode : SitError.Window;
        error = ReadWord(clock, out status.Word);
        if (error == SitError.Ok)
            error = Rd(clock, SitSelect, ref after);
        status.DividerValid = error == SitError.Ok && before == after;
        if (DirectOc(before) || (error == SitError.Ok && DirectOc(after)))
            return SitError.NotDividerMode;
        if (error == SitError.Ok && (!status.DividerValid || Mhz(status.Word) == 0))
            error = SitError.Verify;
        status.WordValid = error == SitError.Ok;
        return error;
    }

    /// <summary>Read status without writing any SiTime logical register.</summary>
    public static SitStatus Probe(SitClock clock)
    {
        var status = new SitStatus();
        if (!clock.Supported)
        {
            status.Error = SitError.Unsupported;
            return status;
        }
        if (!clock.Port.Lock(1000))
        {
            status.Error = SitError.Locked;
            return status;
        }
        clock.EcStatus = 0;
        status.Error = Identify(clock, ref status, false);
        if (status.Error == SitError.Ok)
            status.Error = ReadCpu(clock, ref status);
        status.EcStatus = clock.EcStatus;
        clock.Port.Unlock();
        return status;
    }

    /// <summary>A silent selector failure must not let divider writes reach the SoC window.</summary>
    private static SitError SelectCpu(SitClock clock)
    {
        byte select = 0;
        var error = Wr(clock, SitSelect, CpuSelect);
        if (error == SitError.Ok)
            error = Rd(clock, SitSelect, ref select);
        if (error == SitError.Ok && select != CpuSelect)
            error = SitError.Verify;
        return error;
    }

    /// <summary>MSI Center CPU preamble and before-image, including its intervening SELECT read.</summary>
    private static SitError PrepareCpu(SitClock clock, ref byte original, ref bool changed, ref uint word)
    {
        byte select = 0;
        var error = Rd(clock, SitSelect, ref original);
        if (error != SitError.Ok)
            return error;
        if (original == 0xff)
            return SitError.Window;
        if (DirectOc(original))
            return SitError.NotDividerMode;
        changed = true;
        error = Wr(clock, SitSelect, (byte)(original & ~SelectArm));
        if (error == SitError.Ok)
            error = Rd(clock, SitSelect, ref select);
        if (error == SitError.Ok && select != (byte)(original & ~SelectArm))
            return SitError.Verify;
        if (error == SitError.Ok)
            error = SelectCpu(clock);
        if (error == SitError.Ok)
            error = ReadWord(clock, out word);
        if (error == SitError.Ok && Mhz(word) == 0)
            error = SitError.Verify;
        return error;
    }

    /// <summary>Set the 24-bit fraction low byte first, followed by integer and CPU commit.</summary>
    private static SitError CommitCpu(SitClock clock, uint word)
    {
        for (int i = 0; i < 4; ++i)
        {
            var e = Wr(clock, (ushort)(SitFod + i), (byte)(word >> (i * 8)));
            if (e != SitError.Ok)
                return e;
        }
        byte value = 0;
        var error = Rd(clock, SitSelect, ref value);
        if (error == SitError.Ok && value != CpuSelect)
            return SitError.Verify;
        if (error == SitError.Ok)
            error = Wr(clock, SitSelect, (byte)(value | SelectArm));
        if (error == SitError.Ok)
            error = Rd(clock, SitCommit, ref value);
        if (error == SitError.Ok)
            error = Wr(clock, SitCommit, (byte)(value | CpuApply));
        return error;
    }

    /// <summary>Roll back from an interrupted preamble or divider update and verify the restored image.</summary>
    private static bool RestoreCpu(SitClock clock, in SitStatus previous, byte original, uint word,
                                   bool restoreWord, ref SitStatus status)
    {
        if (Identify(clock, ref status, true) != SitError.Ok || !previous.SameId(status))
            return false;
        byte current = 0;
        if (Rd(clock, SitSelect, ref current) != SitError.Ok || DirectOc(current))
            return false;
        if (restoreWord)
        {
            if (current == 0xff || Wr(clock, SitSelect, (byte)(current & ~SelectArm)) != SitError.Ok ||
                SelectCpu(clock) != SitError.Ok || CommitCpu(clock, word) != SitError.Ok ||
                ReadCpu(clock, ref status) != SitError.Ok || status.Word != word)
                return false;
        }
        if (!restoreWord || original != (CpuSelect | SelectArm))
        {
            byte select = 0;
            if (Wr(clock, SitSelect, original) != SitError.Ok ||
                Rd(clock, SitSelect, ref select) != SitError.Ok || select != original)
                return false;
        }
        return true;
    }

    private static bool Cancelled(SitClock clock) => clock.Port.Cancelled() || (clock.Abort?.Invoke() ?? false);

    private static uint NextTarget(in SitPolicy policy, uint before, uint target)
    {
        uint raw = Raw(before);
        if (policy.Ramp)
        {
            if (target > raw && target - raw > policy.Step)
                return raw + policy.Step;
            if (raw > target && raw - target > policy.Step)
                return raw - policy.Step;
        }
        return target;
    }

    /// <summary>Set the CPU divider and verify it after each step. On error, try to restore the initial image.</summary>
    public static SitResult Set(SitClock clock, in SitPolicy policy, uint target)
    {
        var result = new SitResult();
        if (!clock.Supported)
            result.Error = SitError.Unsupported;
        else if (!policy.Allowed)
            result.Error = SitError.Disabled;
        else if (!PolicyValid(policy) || target < policy.Low || target > policy.High)
            result.Error = SitError.Range;
        if (result.Error != SitError.Ok)
            return result;

        byte initialSelect = 0;
        uint initialWord = 0, expected = 0;
        var initial = new SitStatus();
        bool modified = false, held = false, prepared = false, externalChange = false;
        for (;;)
        {
            var status = new SitStatus();
            result.Error = Cancelled(clock) ? SitError.Cancelled : SitError.Ok;
            if (result.Error != SitError.Ok)
                break;
            held = clock.Port.Lock(1000);
            if (!held)
            {
                result.Error = SitError.Locked;
                break;
            }

            byte original = 0;
            uint before = 0;
            clock.EcStatus = 0;
            result.Error = Identify(clock, ref status, true);
            if (result.Error == SitError.Ok && modified)
            {
                result.Error = ReadCpu(clock, ref status);
                externalChange = result.Error == SitError.Window ||
                                 (result.Error == SitError.Ok && (status.Word != expected || !status.SameId(initial)));
                if (externalChange)
                    result.Error = SitError.Verify;
            }
            if (result.Error == SitError.Ok && Cancelled(clock))
                result.Error = SitError.Cancelled;
            if (result.Error == SitError.Ok)
                result.Error = PrepareCpu(clock, ref original, ref prepared, ref before);
            if (!modified && prepared)
            {
                initial = status;
                initialSelect = original;
                initialWord = before;
            }
            if (result.Error == SitError.Ok && modified && before != expected)
                result.Error = SitError.Verify;
            uint step = result.Error == SitError.Ok ? NextTarget(policy, before, target) : 0;
            if (result.Error == SitError.Ok && (step < policy.Low || step > policy.High || !Encode(step, out expected)))
                result.Error = SitError.Range;
            if (result.Error == SitError.Ok && Cancelled(clock))
                result.Error = SitError.Cancelled;
            if (result.Error == SitError.Ok && before != expected)
            {
                modified = true;
                result.Error = CommitCpu(clock, expected);
            }
            else if (result.Error == SitError.Ok)
            {
                // The vendor setter skips apply for a duplicate. Restore its temporary selector.
                result.Error = Wr(clock, SitSelect, original);
            }
            if (result.Error == SitError.Ok)
            {
                result.Error = ReadCpu(clock, ref status);
                if (result.Error == SitError.Window && before == expected && step == target)
                {
                    // The CPU before-image was verified without applying any change.
                    status.Word = before;
                    status.WordValid = true;
                    result.Error = SitError.Ok;
                }
                if (result.Error == SitError.Ok && status.Word != expected)
                    result.Error = SitError.Verify;
            }
            if (result.Error == SitError.Ok && Cancelled(clock))
                result.Error = SitError.Cancelled;
            if (result.Error == SitError.NotDividerMode)
                externalChange = true;
            status.EcStatus = clock.EcStatus;
            result.Status = status;
            if (result.Error != SitError.Ok)
                break;
            clock.Port.Unlock();
            held = false;
            prepared = false;
            if (step == target)
                return result;
            for (uint ms = policy.DelayMs; ms != 0 && !Cancelled(clock);)
            {
                uint wait = ms < 25 ? ms : 25;
                Pause(clock, wait);
                ms -= wait;
            }
        }

        if (modified || prepared)
        {
            result.Recovery = SitRecovery.RestoreFailed;
            if (!held && !externalChange)
                held = clock.Port.Lock(1000);
            var restored = new SitStatus();
            if (held && !externalChange && RestoreCpu(clock, initial, initialSelect, initialWord, modified, ref restored))
            {
                result.Recovery = SitRecovery.Restored;
                if (modified)
                {
                    restored.EcStatus = result.Status.EcStatus;
                    result.Status = restored;
                }
            }
            else
            {
                result.Status.WordValid = false;
            }
        }
        if (held)
            clock.Port.Unlock();
        result.Status.Error = result.Error;
        return result;
    }
}
