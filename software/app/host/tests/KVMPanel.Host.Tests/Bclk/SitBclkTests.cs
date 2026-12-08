// Port of pc-telemetry sit_bclk_test.c (encoding, identification, protections, sequence, rollback,
// direct_oc_mode, automatic) on the simulated port.

using KVMPanel.Host.Core.Bclk;

namespace KVMPanel.Host.Tests.Bclk;

public sealed class SitBclkTests
{
    internal static readonly SitPolicy Policy = new()
    {
        Allowed = true, Low = SitBclk.Min, High = SitBclk.Max, Step = SitBclk.Step, DelayMs = SitBclk.DelayMs,
    };

    private static uint Raw(uint word) => (uint)(SitBclk.Mhz(word) * 100 + 0.5);

    [Fact]
    public void Encoding()
    {
        Assert.True(SitBclk.Encode(10000, out var word));
        Assert.Equal(0x32000000u, word);
        Assert.True(SitBclk.Encode(10100, out word));
        Assert.Equal(0x3181446du, word);
        Assert.False(SitBclk.Encode(0, out _));
        Assert.False(SitBclk.Encode(65536, out _));
        for (uint raw = 9500; raw <= 10500; ++raw)
        {
            Assert.True(SitBclk.Encode(raw, out word));
            Assert.Equal(raw, Raw(word));
        }
    }

    [Fact]
    public void Identification()
    {
        Assert.True(SitBclk.BoardMatches("MSI", "MS-7E92", "5.A12"));
        Assert.False(SitBclk.BoardMatches("MSI", "MS-7E92", "1.A33"));
        Assert.False(SitBclk.BoardMatches("MSI", "MS-7E99", "5.A12"));
        byte[] table =
        [
            .. "\x00\x06\0\0\x01\x02"u8, .. "AMI\0"u8, .. "5.A12\0\0"u8,
            .. "\x02\x06\0\0\x01\x02"u8, .. "Micro-Star International Co., Ltd.\0"u8, .. "MS-7E92\0\0"u8,
            .. "\x7f\x04\0\0\0\0"u8,
        ];
        Assert.True(SitBclk.SmbiosMatches(table));
        Assert.False(SitBclk.SmbiosMatches(table.AsSpan(0, table.Length - 1)));

        var d = new SimDevice();
        var clock = d.Clock();
        var status = SitBclk.Probe(clock);
        Assert.True(status.WordValid && status.Eclk1 && status.IdValid);
        Assert.Equal(0x32000000u, status.Word);
        Assert.True(d.Commits == 0 && d.Opens == 2 && !d.Invalid && !d.Held);
        Assert.All(d.Calls, c => Assert.False(c.Write));
        d.Chip[9] = 0xff;
        Assert.Equal(SitError.Id, SitBclk.Set(clock, Policy, 10100).Error);
        Assert.Equal(0u, d.Commits);
        d.Chip[9] = 0x91;
        d.Cmos = 0x08;
        Assert.Equal(SitError.Eclk, SitBclk.Set(clock, Policy, 10100).Error);
        Assert.Equal(0u, d.Commits);
        d.Cmos = 0x10;
        Assert.Equal(SitError.Eclk, SitBclk.Set(clock, Policy, 10100).Error);
        Assert.Equal(0u, d.Commits);
        d.Cmos = 0x18;
        d.RtcRoute = false;
        Assert.Equal(SitError.Eclk, SitBclk.Set(clock, Policy, 10100).Error);
        Assert.Equal(0u, d.Commits);
        d.Chip[0x20] = 0x3d;
        Assert.Equal(SitError.Window, SitBclk.Probe(clock).Error);
        Assert.Equal(0u, d.Commits);
    }

    [Fact]
    public void Protections()
    {
        var d = new SimDevice();
        var clock = d.Clock();
        clock.Supported = false;
        Assert.Equal(SitError.Unsupported, SitBclk.Set(clock, Policy, 10100).Error);
        Assert.Equal(0u, d.Accesses);
        clock.Supported = true;
        var off = Policy;
        off.Allowed = false;
        Assert.Equal(SitError.Disabled, SitBclk.Set(clock, off, 10100).Error);
        Assert.Equal(0u, d.Accesses);
        Assert.Equal(SitError.Range, SitBclk.Set(clock, Policy, 9499).Error);
        Assert.Equal(0u, d.Accesses);
        Assert.Equal(SitError.Range, SitBclk.Set(clock, Policy, 10501).Error);
        Assert.Equal(0u, d.Accesses);
        d.RejectLock = 1;
        Assert.Equal(SitError.Locked, SitBclk.Set(clock, Policy, 10100).Error);
        Assert.Equal(0u, d.Accesses);
        Assert.True(d.LockTimeout == 1000 && !d.Held);
        d.EcBusy = true;
        Assert.Equal(SitError.Busy, SitBclk.Set(clock, Policy, 10100).Error);
        Assert.True(d.Packets == 0 && !d.Held);
        d.EcBusy = false;
        d.NeverComplete = true;
        Assert.Equal(SitError.Timeout, SitBclk.Set(clock, Policy, 10100).Error);
        Assert.True(d.Packets == 1 && !d.Held);

        d = new SimDevice();
        clock = d.Clock();
        d.InjectStatus = 0x11;
        Assert.Equal(SitError.EcStatus, SitBclk.Set(clock, Policy, 10100).Error);
        Assert.True(d.Packets == 3 && !d.Held);

        d = new SimDevice();
        clock = d.Clock();
        d.InjectStatus = 0x11;
        d.InjectTrigger = 2;
        Assert.Equal(SitError.Ok, SitBclk.Set(clock, Policy, 10100).Error);
        Assert.True(d.Commits == 1 && !d.Held);
    }

    [Fact]
    public void Sequence()
    {
        var d = new SimDevice();
        var clock = d.Clock();
        var result = SitBclk.Set(clock, Policy, 10100);
        Assert.Equal(SitError.Ok, result.Error);
        Assert.Equal(0x3181446du, result.Status.Word);
        Assert.True(result.Status.WordValid);
        Operation[] expected =
        [
            new(8, false, 0x55), new(9, false, 0x91),
            new(0x20, false, 0xfd), new(0x20, true, 0x7d), new(0x20, false, 0x7d), new(0x20, true, 0x7d), new(0x20, false, 0x7d),
            new(0x1b, false, 0), new(0x1c, false, 0), new(0x1d, false, 0), new(0x1e, false, 0x32),
            new(0x1b, true, 0x6d), new(0x1c, true, 0x44), new(0x1d, true, 0x81), new(0x1e, true, 0x31),
            new(0x20, false, 0x7d), new(0x20, true, 0xfd), new(0x23, false, 0x04), new(0x23, true, 0x14),
            new(0x20, false, 0xfd),
            new(0x1b, false, 0x6d), new(0x1c, false, 0x44), new(0x1d, false, 0x81), new(0x1e, false, 0x31),
            new(0x20, false, 0xfd),
        ];
        Assert.Equal(expected, d.Calls);
        Assert.Equal(d.Operations * 3, d.Packets);
        Assert.Equal((uint)d.Packets, d.DelayCount);
        for (int i = 0; i < d.Operations; ++i)
        {
            Assert.Equal(new Packet(2, 0xd0, 0), d.Trace[i * 3]);
            Assert.Equal(new Packet(2, 0xd1, (byte)expected[i].Address), d.Trace[i * 3 + 1]);
            var p = d.Trace[i * 3 + 2];
            Assert.Equal(0xd2, p.Command);
            Assert.Equal(expected[i].Write ? 2 : 0x82, p.Protocol);
        }
        Assert.True(d.LockAttempts == 1 && !d.Invalid && !d.Held);
        Assert.Equal(SitError.Ok, SitBclk.Set(clock, Policy, 10100).Error);
        Assert.Equal(1u, d.Commits);

        d = new SimDevice();
        clock = d.Clock();
        d.Chip[0x20] = 0x3d;
        d.IgnoreCpuSelect = true;
        var rejected = SitBclk.Set(clock, Policy, 10100);
        Assert.Equal(SitError.Verify, rejected.Error);
        Assert.Equal(SitRecovery.Restored, rejected.Recovery);
        Assert.False(d.Invalid);
        Assert.True(d.Chip[0x20] == 0x3d && d.Commits == 0);
        Assert.All(d.Calls, c => Assert.True(!c.Write || c.Address == 0x20));
    }

    [Fact]
    public void Rollback()
    {
        var d = new SimDevice();
        var clock = d.Clock();
        d.CorruptCommit = 1;
        var result = SitBclk.Set(clock, Policy, 10100);
        Assert.Equal(SitError.Verify, result.Error);
        Assert.Equal(SitRecovery.Restored, result.Recovery);
        Assert.True(result.Status.WordValid);
        Assert.Equal(0x32000000u, result.Status.Word);
        Assert.True(d.Commits == 2 && d.Chip[0x20] == 0xfd && !d.Held && !d.Invalid);

        var ramp = Policy;
        ramp.Ramp = true;
        d = new SimDevice();
        clock = d.Clock();
        d.FailCommit = 2;
        result = SitBclk.Set(clock, ramp, 10030);
        Assert.Equal(SitError.EcStatus, result.Error);
        Assert.Equal(SitRecovery.Restored, result.Recovery);
        Assert.Equal(0x11, result.Status.EcStatus);
        Assert.Equal(0x32000000u, result.Status.Word);
        Assert.True(d.Commits == 3 && d.LockAttempts == 2 && !d.Held && !d.Invalid);

        d = new SimDevice();
        clock = d.Clock();
        d.CancelCommit = 1;
        d.RejectLock = 2;
        result = SitBclk.Set(clock, ramp, 10030);
        Assert.Equal(SitError.Cancelled, result.Error);
        Assert.Equal(SitRecovery.RestoreFailed, result.Recovery);
        Assert.False(result.Status.WordValid);
        Assert.True(d.Commits == 1 && !d.Held);

        d = new SimDevice();
        clock = d.Clock();
        result = SitBclk.Set(clock, ramp, 10025);
        Assert.Equal(SitError.Ok, result.Error);
        Assert.True(d.Commits == 3 && d.LockAttempts == 3);
        Assert.Equal(10025u, Raw(result.Status.Word));
    }

    [Theory]
    [InlineData(0xc8)]
    [InlineData(0x88)]
    public void DirectOcModeIsReadOnly(byte selector)
    {
        var d = new SimDevice();
        d.Chip[0x20] = selector;
        d.Chip[0x23] = 0;
        d.Chip[0x14] = 0x48;
        d.Chip[0x15] = 0x03;
        var clock = d.Clock();
        var status = SitBclk.Probe(clock);
        Assert.Equal(SitError.NotDividerMode, status.Error);
        Assert.False(status.WordValid);
        Assert.True(status.IdValid && status.Eclk1 && status.WriteRoute);
        Assert.Equal(selector == 0xc8, status.DividerValid);
        if (status.DividerValid)
            Assert.Equal(0x32000000u, status.Word);
        int previous = d.Operations;
        var result = SitBclk.Set(clock, Policy, 10100);
        Assert.Equal(SitError.NotDividerMode, result.Error);
        Assert.Equal(result.Error, result.Status.Error);
        Assert.False(result.Status.WordValid);
        Assert.Equal(SitRecovery.NoRollback, result.Recovery);
        Assert.True(d.Operations == previous + 3 && d.Chip[0x20] == selector);
        Assert.True(d.Commits == 0 && !d.Held && !d.Invalid);
        Assert.All(d.Calls, c => Assert.False(c.Write));
    }

    [Theory]
    [InlineData(0u)]
    [InlineData(1u)]
    public void DirectOcDuringRampIsNotRolledBack(uint cancelAfterStep)
    {
        var d = new SimDevice { SelectOnRamp = 0xc8, CancelCommit = cancelAfterStep };
        var clock = d.Clock();
        var ramp = Policy;
        ramp.Ramp = true;
        var result = SitBclk.Set(clock, ramp, 10030);
        Assert.Equal(cancelAfterStep != 0 ? SitError.Cancelled : SitError.NotDividerMode, result.Error);
        Assert.Equal(SitRecovery.RestoreFailed, result.Recovery);
        Assert.False(result.Status.WordValid);
        Assert.True(d.Commits == 1 && d.Chip[0x20] == 0xc8 && !d.Held);
        bool firstCommit = false;
        foreach (var call in d.Calls)
        {
            Assert.True(!firstCommit || !call.Write);
            if (call.Address == 0x23 && call.Write)
                firstCommit = true;
        }
    }

    [Fact]
    public void Automatic()
    {
        var config = new BclkAutoConfig
        {
            Base = 10000, Middle = 10050, High = 10100, LoadMiddle = 40, LoadHigh = 75,
            Hysteresis = 8, Temperature = 80, Power = 150, DwellSeconds = 20,
        };
        var readings = new BclkReadings { Load = 80, Temperature = 76, Power = 130, SampledMs = 100 };
        Assert.True(BclkAuto.Valid(config, Policy));
        Assert.False(BclkAuto.Protected(config, readings, 200, false));
        Assert.True(BclkAuto.Protected(config, readings, 7000, false));
        Assert.Equal(0u, BclkAuto.Target(config, readings, false, 10000, 19999));
        Assert.Equal(10100u, BclkAuto.Target(config, readings, false, 10000, 20000));
        readings.Load = 70;
        Assert.Equal(0u, BclkAuto.Target(config, readings, false, 10100, 20000));
        Assert.Equal(10050u, BclkAuto.Target(config, readings, false, 10000, 20000));
        readings.Load = 31;
        Assert.Equal(10000u, BclkAuto.Target(config, readings, false, 10050, 20000));
        readings.Temperature = 80;
        Assert.True(BclkAuto.Protected(config, readings, 200, false));
        Assert.Equal(10000u, BclkAuto.Target(config, readings, true, 10100, 1));
        readings.Temperature = 78;
        Assert.False(BclkAuto.Protected(config, readings, 200, false));
        Assert.True(BclkAuto.Protected(config, readings, 200, true));
        readings.Temperature = 76;
        readings.Power = 149;
        Assert.False(BclkAuto.Protected(config, readings, 200, false));
        Assert.True(BclkAuto.Protected(config, readings, 200, true));
        readings.Power = double.NaN;
        Assert.True(BclkAuto.Protected(config, readings, 200, false));
    }

    [Fact]
    public void AutomaticEdgeCases()
    {
        var config = new BclkAutoConfig
        {
            Base = 10000, Middle = 10050, High = 10100, LoadMiddle = 40, LoadHigh = 75,
            Hysteresis = 8, Temperature = 80, Power = 150, DwellSeconds = 20,
        };
        // Validity: presets ordered inside the policy, thresholds and limits in range.
        Assert.False(BclkAuto.Valid(config with { Base = 9499 }, Policy));
        Assert.False(BclkAuto.Valid(config with { High = 10501 }, Policy));
        Assert.False(BclkAuto.Valid(config with { Middle = 10200 }, Policy));
        Assert.False(BclkAuto.Valid(config with { Hysteresis = 40 }, Policy));
        Assert.False(BclkAuto.Valid(config with { LoadHigh = 40 }, Policy));
        Assert.False(BclkAuto.Valid(config with { LoadHigh = 101 }, Policy));
        Assert.False(BclkAuto.Valid(config with { Temperature = 4 }, Policy));
        Assert.False(BclkAuto.Valid(config with { Temperature = 116 }, Policy));
        Assert.False(BclkAuto.Valid(config with { Power = 501 }, Policy));
        Assert.False(BclkAuto.Valid(config with { DwellSeconds = 0 }, Policy));
        Assert.False(BclkAuto.Valid(config with { DwellSeconds = 3601 }, Policy));
        Assert.True(BclkAuto.Valid(config with { Base = 9500, Middle = 9500, High = 10500, LoadHigh = 100 }, Policy));

        // Never sampled, exactly fresh and just stale.
        var readings = new BclkReadings { Load = 50, Temperature = 60, Power = 100, SampledMs = 0 };
        Assert.True(BclkAuto.Protected(config, readings, 200, false));
        readings.SampledMs = 1000;
        Assert.False(BclkAuto.Protected(config, readings, 7000, false));
        Assert.True(BclkAuto.Protected(config, readings, 7001, false));
        // Protection holds at base and returns to base from any preset, ignoring dwell.
        Assert.Equal(0u, BclkAuto.Target(config, readings, true, 10000, 0));
        Assert.Equal(10000u, BclkAuto.Target(config, readings, true, 10050, 0));
        // Hysteresis keeps the high preset down to 67 % and the middle one down to 32 %.
        readings.Load = 67;
        Assert.Equal(0u, BclkAuto.Target(config, readings, false, 10100, 20000));
        readings.Load = 66.9;
        Assert.Equal(10050u, BclkAuto.Target(config, readings, false, 10100, 20000));
        readings.Load = 32;
        Assert.Equal(0u, BclkAuto.Target(config, readings, false, 10050, 20000));
        readings.Load = 31.9;
        Assert.Equal(10000u, BclkAuto.Target(config, readings, false, 10050, 20000));
        readings.Load = 40;
        Assert.Equal(10050u, BclkAuto.Target(config, readings, false, 10000, 20000));
    }

    [Fact]
    public void ErrorNamesMatchC()
    {
        string[] names =
        [
            "ok", "unsupported_board", "write_disabled", "mutex_unavailable", "provider_io",
            "ec_busy", "ec_timeout", "ec_status", "chip_id", "eclk1_required", "cpu_window_unavailable",
            "out_of_range", "readback_mismatch", "cancelled", "not_divider_mode",
        ];
        for (int i = 0; i < names.Length; ++i)
            Assert.Equal(names[i], SitBclk.ErrorName((SitError)i));
        Assert.Equal("unknown_error", SitBclk.ErrorName((SitError)names.Length));
        Assert.Equal("unknown_error", SitBclk.ErrorName((SitError)(-1)));
    }

    [Fact]
    public void PolicyValidation()
    {
        Assert.True(SitBclk.PolicyValid(Policy));
        Assert.False(SitBclk.PolicyValid(Policy with { Low = 10100, High = 10000 }));
        Assert.False(SitBclk.PolicyValid(Policy with { Step = 0 }));
        Assert.False(SitBclk.PolicyValid(Policy with { Step = 101 }));
        Assert.False(SitBclk.PolicyValid(Policy with { DelayMs = 60001 }));
        Assert.False(SitBclk.PolicyValid(Policy with { Low = 1953 }));
        Assert.True(SitBclk.PolicyValid(Policy with { Low = 1954, High = 65535, Step = 100, DelayMs = 60000 }));
        Assert.Equal(0, SitBclk.Mhz(0x00ffffff));
        Assert.Equal(0, SitBclk.Mhz(uint.MaxValue));
    }
}
