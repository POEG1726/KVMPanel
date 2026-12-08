using System.Text.RegularExpressions;
using KVMPanel.Host.Core.Bclk;
using KVMPanel.Host.Core.Telemetry;
using KVMPanel.Host.Core.Usb;
using Microsoft.Win32;
using Contracts = KVMPanel.Host.Contracts;

namespace KVMPanel.Host.Tests.Bclk;

/// <summary>The simulated device with a hook on the 25 ms ramp wait, so a test can act in the middle of a ramp.</summary>
internal sealed class GatedDevice : SimDevice
{
    public Action? OnRampWait;

    public override void Delay(uint milliseconds)
    {
        base.Delay(milliseconds);
        if (milliseconds == 25)
            OnRampWait?.Invoke();
    }
}

public sealed class BclkControllerTests : IDisposable
{
    private readonly string keyPath = @"Software\KVMPanel\Test-" + Guid.NewGuid().ToString("N");
    private readonly string logDirectory = Path.Combine(Path.GetTempPath(), "kvmpanel-bclk-" + Guid.NewGuid().ToString("N"));
    private readonly List<BclkController> controllers = [];
    private ulong now = 1_000_000;
    private bool local = true;

    public void Dispose()
    {
        foreach (var controller in controllers)
            controller.Dispose();
        Registry.CurrentUser.DeleteSubKeyTree(keyPath, throwOnMissingSubKey: false);
        if (Directory.Exists(logDirectory))
            Directory.Delete(logDirectory, recursive: true);
    }

    private BclkController Create(Func<CancellationToken, ISitPort?> open)
    {
        // The fake clock only moves when a test says so, so the worker waits for a signal instead of a real timeout.
        var controller = new BclkController(open, () => local, logDirectory, keyPath, () => Interlocked.Read(ref now),
                                            (handle, _) => handle.WaitOne());
        controllers.Add(controller);
        return controller;
    }

    /// <summary>A device whose packet and operation logs fit many probes and ramps.</summary>
    private static SimDevice Device() => new() { TraceLimit = 1 << 20, CallLimit = 1 << 18 };

    private static GatedDevice Gated() => new() { TraceLimit = 1 << 20, CallLimit = 1 << 18 };

    /// <summary>Queue a request after a fake tick so the result gets a newer CheckedMs.</summary>
    private ulong Queue(BclkController controller, string action, uint target)
    {
        Settle(controller);
        ulong before = controller.Snapshot().CheckedMs;
        Interlocked.Increment(ref now);
        Assert.Null(controller.Request(action, target));
        return before;
    }

    private BclkController Started(SimDevice device)
    {
        var controller = Create(_ => device);
        Assert.True(controller.Start());
        return controller;
    }

    private static void WaitFor(Func<bool> condition)
    {
        var deadline = Environment.TickCount64 + 10000;
        while (!condition())
        {
            Assert.True(Environment.TickCount64 < deadline, "timed out waiting for the BCLK worker");
            Thread.Sleep(5);
        }
    }

    /// <summary>Wait until the worker is blocked at the current fake time with no signal pending,
    /// so moving the fake clock cannot race with its schedule check.</summary>
    private void Settle(BclkController controller) => WaitFor(() => controller.IdleAt(Interlocked.Read(ref now)));

    private void WaitIdle(BclkController controller, ulong after = 0) =>
        WaitFor(() => controller.Snapshot() is { Busy: false } v && v.CheckedMs > after &&
                      controller.IdleAt(Interlocked.Read(ref now)));

    private void Advance(BclkController controller, ulong ms)
    {
        Settle(controller);
        Interlocked.Add(ref now, ms);
        controller.Wake();
        Settle(controller);
    }

    private static Contracts.BclkSettings Settings(uint dwell = 20, bool ramp = true) =>
        new(new Contracts.BclkPolicy(false, ramp, SitBclk.Min, SitBclk.Max, SitBclk.Step, SitBclk.DelayMs),
            new Contracts.BclkAuto(10000, 10050, 10100, 40, 75, 8, 80, 150, dwell));

    private static Sample CpuSample(double load, double tctl, double ppt, double bclk = double.NaN)
    {
        var sample = new Sample();
        sample.Begin(true);
        sample.Put("cpu.load", "CPU", load);
        sample.Put("cpu.tctl", "Tctl", tctl);
        sample.Put("cpu.ppt", "PPT", ppt);
        sample.Put("cpu.bclk", "BCLK", bclk);
        return sample;
    }

    private string[] LogLines()
    {
        var path = Path.Combine(logDirectory, "BCLK.log");
        return File.Exists(path) ? File.ReadAllText(path).Split("\r\n", StringSplitOptions.RemoveEmptyEntries) : [];
    }

    private static readonly Regex Timestamp = new(@"^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3}Z ");

    [Fact]
    public void LogLineMatchesC()
    {
        var result = new SitResult
        {
            Error = SitError.Verify, Recovery = SitRecovery.Restored,
            Status = new SitStatus { WordValid = true, Word = 0x32000000, EcStatus = 0x11 },
        };
        Assert.Equal("2026-12-08T03:04:05.006Z source=local target=101.05 MHz readback=100.00000 result=readback_mismatch ec=11 rollback=restored\r\n",
                     BclkController.FormatLog(new DateTime(2026, 12, 8, 3, 4, 5, 6, DateTimeKind.Utc), "local", 10105, result));
        result = new SitResult { Error = SitError.Cancelled, Recovery = SitRecovery.RestoreFailed };
        Assert.Equal("2026-01-02T00:00:00.000Z source=auto-fallback target=100.00 MHz readback=unavailable result=cancelled ec=00 rollback=failed\r\n",
                     BclkController.FormatLog(new DateTime(2026, 1, 2, 0, 0, 0, DateTimeKind.Utc), "auto-fallback", 10000, result));
    }

    [Fact]
    public void ConfigureArmSetAndView()
    {
        var device = Device();
        var controller = Started(device);
        Assert.False(controller.View().Armed);
        // Arming needs a probed write route first.
        Assert.Equal("eclk1_required", controller.Configure(Settings(), arm: true, automatic: false));
        Assert.Equal("write_disabled", controller.Request("set", 10100));

        Assert.True(controller.Monitor(true));
        WaitIdle(controller);
        var view = controller.View();
        Assert.True(view.Monitoring && view.Clock.WordValid && view.Clock.IdValid && view.Clock.WriteRoute);
        Assert.Equal(0x5591, view.Clock.ChipId);
        Assert.Equal(0x32000000u, view.Clock.Word);
        Assert.Equal(100.0, view.Clock.Mhz);
        Assert.Equal("ok", view.Clock.Error);
        Assert.True(view.Compiled && view.Supported);

        Assert.Null(controller.Configure(Settings(ramp: false), arm: true, automatic: false));
        Assert.True(controller.View().Armed);
        Assert.Equal("out_of_range", controller.Request("set", 10501));
        WaitIdle(controller, Queue(controller, "set", 10100));

        view = controller.View();
        Assert.Equal(10100u, view.LastTarget);
        Assert.Equal("ok", view.LastError);
        Assert.Equal("none", view.LastRecovery);
        Assert.Equal(0x3181446du, view.Clock.Word);
        Assert.True(view.Clock.WordValid);
        Assert.False(view.LogFailed);
        Assert.Equal(1u, device.Commits);
        var line = Assert.Single(LogLines());
        Assert.Matches(Timestamp, line);
        Assert.EndsWith(" source=local target=101.00 MHz readback=101.00000 result=ok ec=00 rollback=none", line);

        // Raise steps from the read-back value by the policy step.
        WaitIdle(controller, Queue(controller, "raise", 0));
        Assert.Equal(10110u, controller.View().LastTarget);
        Assert.Equal(10110u, (uint)(SitBclk.Mhz(controller.View().Clock.Word) * 100 + 0.5));
        WaitIdle(controller, Queue(controller, "lower", 0));
        Assert.Equal(10100u, controller.View().LastTarget);
        Assert.False(device.Invalid || device.Held);
        Assert.Throws<ArgumentOutOfRangeException>(() => controller.Request("stop", 0));
    }

    [Fact]
    public void SettingsArePersistedInTheCBinaryValue()
    {
        var device = Device();
        var controller = Started(device);
        Assert.True(controller.Monitor(true));
        WaitIdle(controller);
        var settings = new Contracts.BclkSettings(new Contracts.BclkPolicy(true, false, 9900, 10300, 5, 250),
                                                  new Contracts.BclkAuto(9900, 10000, 10200, 30, 70, 5, 85, 120, 15));
        Assert.Null(controller.Configure(settings, arm: false, automatic: false));
        using (var key = Registry.CurrentUser.OpenSubKey(keyPath))
        {
            Assert.NotNull(key);
            Assert.Equal(RegistryValueKind.Binary, key.GetValueKind("BclkParametersV1"));
            var bytes = Assert.IsType<byte[]>(key.GetValue("BclkParametersV1"));
            uint[] words = new uint[14];
            Buffer.BlockCopy(bytes, 0, words, 0, bytes.Length);
            Assert.Equal([9900u, 10300, 5, 250, 0, 9900, 10000, 10200, 30, 70, 5, 85, 120, 15], words);
        }
        // Allowed is session-only: the view never reports it.
        Assert.Equal(settings with { Policy = settings.Policy with { Allowed = false } }, controller.View().Settings);
        Assert.False(controller.View().Armed);

        var reloaded = Create(_ => Device());
        Assert.True(reloaded.Start());
        Assert.Equal(settings with { Policy = settings.Policy with { Allowed = false } }, reloaded.View().Settings);

        // An invalid policy falls back to the defaults.
        using (var key = Registry.CurrentUser.CreateSubKey(keyPath))
            key.SetValue("BclkParametersV1", new byte[56], RegistryValueKind.Binary);
        var defaults = Create(_ => Device());
        Assert.True(defaults.Start());
        Assert.Equal(Settings() with { Policy = Settings().Policy with { Allowed = false } }, defaults.View().Settings);

        // Validation happens before any state check.
        Assert.Equal("out_of_range", controller.Configure(settings with { Policy = settings.Policy with { Step = 0 } }, false, false));
        Assert.Equal("out_of_range", controller.Configure(settings, arm: false, automatic: true));
    }

    [Fact]
    public void NotLocalSessionRefusesArming()
    {
        var device = Device();
        var controller = Started(device);
        Assert.True(controller.Monitor(true));
        WaitIdle(controller);
        local = false;
        Assert.Equal("write_disabled", controller.Configure(Settings(), arm: true, automatic: false));
        Assert.False(controller.View().Armed);
        Assert.Null(controller.Configure(Settings(), arm: false, automatic: false));
        local = true;
        Assert.Null(controller.Configure(Settings(), arm: true, automatic: false));
        local = false;
        Assert.Equal("write_disabled", controller.Request("set", 10100));
        Assert.Equal(0u, device.Commits);
    }

    [Fact]
    public void DisarmDuringARampCancelsAndRestores()
    {
        var device = Gated();
        var controller = Started(device);
        Assert.True(controller.Monitor(true));
        WaitIdle(controller);
        Assert.Null(controller.Configure(Settings(), arm: true, automatic: false));
        using var inRamp = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        device.OnRampWait = () =>
        {
            inRamp.Set();
            release.Wait(10000);
        };
        ulong before = Queue(controller, "set", 10050);
        Assert.True(inRamp.Wait(10000));
        Assert.True(controller.Snapshot().Busy);
        Assert.Equal("ec_busy", controller.Configure(Settings(), arm: true, automatic: false));
        Assert.False(controller.Monitor(true));
        controller.Disarm();
        Assert.False(controller.View().Armed);
        release.Set();
        WaitIdle(controller, before);

        var view = controller.View();
        Assert.Equal("cancelled", view.LastError);
        Assert.Equal("restored", view.LastRecovery);
        Assert.False(view.Armed);
        Assert.Equal(0x32000000u, view.Clock.Word);
        Assert.Equal(2u, device.Commits); // one ramp step, then the rollback
        Assert.Equal(SitBclk.Base, (uint)(SitBclk.Mhz(device.Chip[0x1b] | (uint)device.Chip[0x1c] << 8 |
                                                         (uint)device.Chip[0x1d] << 16 | (uint)device.Chip[0x1e] << 24) * 100 + 0.5));
        Assert.EndsWith(" source=local target=100.50 MHz readback=100.00000 result=cancelled ec=00 rollback=restored",
                        Assert.Single(LogLines()));
        Assert.Equal("write_disabled", controller.Request("set", 10100));
        Assert.False(device.Invalid || device.Held);
    }

    [Fact]
    public void MonitorOnAndOff()
    {
        var device = Device();
        var opened = 0;
        var controller = Create(_ =>
        {
            ++opened;
            return device;
        });
        Assert.False(controller.Monitor(true)); // no worker yet
        Assert.True(controller.Start());
        Assert.True(controller.Monitor(true));
        WaitIdle(controller);
        ulong first = controller.Snapshot().CheckedMs;
        Assert.True(controller.View().Monitoring);
        Assert.Equal(1, opened);

        // The next read waits for the monitor period.
        Advance(controller, BclkController.MonitorMs - 1);
        Assert.Equal(first, controller.Snapshot().CheckedMs);
        Advance(controller, 1);
        WaitIdle(controller, first);
        Assert.Equal(first + BclkController.MonitorMs, controller.Snapshot().CheckedMs);
        Assert.Equal(1, opened); // the provider stays open

        Assert.True(controller.Monitor(false));
        Assert.False(controller.View().Monitoring);
        ulong last = controller.Snapshot().CheckedMs;
        Advance(controller, 3 * BclkController.MonitorMs);
        Assert.Equal(last, controller.Snapshot().CheckedMs);
        Assert.Equal(0u, device.Commits);
        Assert.All(device.Calls, c => Assert.False(c.Write));
        controller.Dispose();
        Assert.True(device.Disposed);
        Assert.False(controller.Monitor(true));
    }

    [Fact]
    public void UnsupportedBoardStopsMonitoringAndProviderErrorsRetry()
    {
        var controller = Create(_ => null);
        Assert.True(controller.Start());
        Assert.True(controller.Monitor(true));
        WaitIdle(controller);
        var view = controller.View();
        Assert.False(view.Monitoring);
        Assert.False(view.Supported);
        Assert.Equal("unsupported_board", view.Clock.Error);
        Assert.Equal("unsupported_board", controller.HostStatus().State);

        int attempts = 0;
        var device = Device();
        var retry = Create(_ => ++attempts == 1 ? throw new SitPortOpenException(SitError.Locked) : device);
        Assert.True(retry.Start());
        Assert.True(retry.Monitor(true));
        WaitIdle(retry);
        Assert.True(retry.View().Monitoring);
        Assert.Equal("mutex_unavailable", retry.View().Clock.Error);
        ulong first = retry.Snapshot().CheckedMs;
        Advance(retry, BclkController.MonitorMs);
        WaitIdle(retry, first);
        Assert.Equal("ok", retry.View().Clock.Error);
        Assert.Equal(2, attempts);
    }

    [Fact]
    public void HostStatusMatchesC()
    {
        var device = Device();
        var controller = Started(device);
        Assert.Equal(new HostBclk("not_sampled", ulong.MaxValue, 0, 0, 0, false, false, false, false, false, false),
                     controller.HostStatus());
        controller.Sample(CpuSample(10, 50, 60, 99.9876));
        Assert.Equal(new HostBclk("not_sampled", ulong.MaxValue, 0, 99988, 0, false, false, false, false, false, false),
                     controller.HostStatus());

        Assert.True(controller.Monitor(true));
        WaitIdle(controller);
        Assert.Null(controller.Configure(Settings(), arm: true, automatic: false));
        Advance(controller, 1234);
        Assert.Equal(new HostBclk("ok", 1234, 100000, 99988, 0x5591, true, true, true, false, true, false),
                     controller.HostStatus());

        // Just fresh, then stale: the cached chip values are withheld.
        Interlocked.Add(ref now, 3 * BclkController.MonitorMs - 1234);
        Assert.Equal("ok", controller.HostStatus().State);
        Interlocked.Increment(ref now);
        Assert.Equal(new HostBclk("stale", 3 * BclkController.MonitorMs + 1, 0, 99988, 0, false, false, true, false, true, false),
                     controller.HostStatus());

        // Direct OC: not_divider_mode, and armed is reported false.
        device.Chip[0x20] = 0xc8;
        ulong before = controller.Snapshot().CheckedMs;
        controller.Wake();
        WaitIdle(controller, before);
        Assert.Equal(new HostBclk("not_divider_mode", 0, 0, 99988, 0x5591, true, true, false, false, true, false),
                     controller.HostStatus());
        Assert.True(controller.View().Armed);
        Assert.Equal("not_divider_mode", controller.Request("set", 10100));
        Assert.Equal("not_divider_mode", controller.Configure(Settings(), arm: true, automatic: false));
        Assert.Null(controller.View().Clock.Mhz);

        controller.Sample(CpuSample(10, 50, 60));
        Assert.Equal(0u, controller.HostStatus().FchKhz);
        Assert.Null(controller.View().FchMhz);
    }

    [Fact]
    public void AutomaticModePicksTargetsFromSamples()
    {
        var device = Device();
        var controller = Started(device);
        Assert.True(controller.Monitor(true));
        WaitIdle(controller);
        // Automatic needs arming and valid presets.
        Assert.Equal("out_of_range", controller.Configure(Settings(dwell: 1), arm: false, automatic: true));
        ulong start = controller.Snapshot().CheckedMs;
        Interlocked.Increment(ref now);
        Assert.Null(controller.Configure(Settings(dwell: 1), arm: true, automatic: true));
        Assert.True(controller.View().Automatic);
        WaitIdle(controller, start); // the immediate read that starts automatic mode
        start = controller.Snapshot().CheckedMs;

        // High load after the dwell: ramp to the high preset.
        Interlocked.Add(ref now, BclkAuto.PollMs);
        controller.Sample(CpuSample(80, 60, 100));
        controller.Wake();
        WaitIdle(controller, start);
        var view = controller.View();
        Assert.Equal(10100u, view.LastTarget);
        Assert.Equal("ok", view.LastError);
        Assert.True(view.Automatic);
        Assert.False(view.Protection);
        Assert.Equal(10, (int)device.Commits); // 0.10 MHz steps with ramping on
        Assert.EndsWith(" source=auto target=101.00 MHz readback=101.00000 result=ok ec=00 rollback=none", LogLines()[^1]);

        // Middle load inside the high hysteresis band holds the high preset.
        ulong checkedMs = controller.Snapshot().CheckedMs;
        Interlocked.Add(ref now, BclkAuto.PollMs);
        controller.Sample(CpuSample(70, 60, 100));
        controller.Wake();
        WaitIdle(controller, checkedMs);
        Assert.Equal(10100u, controller.View().LastTarget);
        Assert.Single(LogLines());
        Assert.Equal(0x3181446du, controller.View().Clock.Word);

        // Overheating: protection drops straight to the base preset without ramping.
        checkedMs = controller.Snapshot().CheckedMs;
        Interlocked.Add(ref now, BclkAuto.PollMs);
        controller.Sample(CpuSample(80, 85, 100));
        controller.Wake();
        WaitIdle(controller, checkedMs);
        view = controller.View();
        Assert.Equal(10000u, view.LastTarget);
        Assert.True(view.Automatic && view.Protection);
        Assert.Equal(11, (int)device.Commits);
        Assert.Equal(0x32000000u, view.Clock.Word);
        Assert.True(controller.HostStatus().Automatic);

        // Still latched at 78 °C (release below 77), then released at 70 °C with moderate load.
        checkedMs = controller.Snapshot().CheckedMs;
        Interlocked.Add(ref now, BclkAuto.PollMs);
        controller.Sample(CpuSample(50, 78, 100));
        controller.Wake();
        WaitIdle(controller, checkedMs);
        Assert.True(controller.View().Protection);
        Assert.Equal(11, (int)device.Commits);
        checkedMs = controller.Snapshot().CheckedMs;
        Interlocked.Add(ref now, BclkAuto.PollMs);
        controller.Sample(CpuSample(50, 70, 100));
        controller.Wake();
        WaitIdle(controller, checkedMs);
        view = controller.View();
        Assert.False(view.Protection);
        Assert.Equal(10050u, view.LastTarget);
        Assert.Equal(16, (int)device.Commits);

        // A change made behind the controller's back is a read-back fault: fall back to base and stop.
        SitBclk.Encode(10200, out var foreign);
        for (int i = 0; i < 4; ++i)
            device.Chip[0x1b + i] = (byte)(foreign >> (i * 8));
        checkedMs = controller.Snapshot().CheckedMs;
        Interlocked.Add(ref now, BclkAuto.PollMs);
        controller.Sample(CpuSample(50, 60, 100));
        controller.Wake();
        WaitIdle(controller, checkedMs);
        view = controller.View();
        Assert.False(view.Automatic);
        Assert.True(view.Armed);
        Assert.Equal(10000u, view.LastTarget);
        Assert.Equal(0x32000000u, view.Clock.Word);
        Assert.EndsWith(" source=auto-readback-fallback target=100.00 MHz readback=100.00000 result=ok ec=00 rollback=none",
                        LogLines()[^1]);
        Assert.False(device.Invalid || device.Held);
    }

    [Fact]
    public void StaleSamplesProtectAutomaticMode()
    {
        var device = Device();
        var controller = Started(device);
        Assert.True(controller.Monitor(true));
        WaitIdle(controller);
        ulong checkedMs = controller.Snapshot().CheckedMs;
        Interlocked.Increment(ref now);
        Assert.Null(controller.Configure(Settings(dwell: 1), arm: true, automatic: true));
        WaitIdle(controller, checkedMs);
        checkedMs = controller.Snapshot().CheckedMs;
        // No sample at all: protected at base, so no change is attempted.
        Advance(controller, BclkAuto.PollMs);
        WaitIdle(controller, checkedMs);
        var view = controller.View();
        Assert.True(view.Automatic && view.Protection);
        Assert.Equal(0u, view.LastTarget);
        Assert.Equal(0u, device.Commits);
        Assert.Empty(LogLines());
    }

    [Fact]
    public void DisposeWithoutStartAndTwice()
    {
        var controller = new BclkController(_ => null, () => true, logDirectory);
        controller.Dispose();
        controller.Dispose();
        controller.Disarm();
        Assert.Equal("ec_busy", controller.Configure(Settings(), false, false));
    }
}
