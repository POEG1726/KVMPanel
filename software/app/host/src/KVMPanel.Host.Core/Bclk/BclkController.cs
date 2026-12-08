// Port of pc-telemetry bclk_control.c / bclk_control.h: the BCLK worker thread, cached view and requests.

using System.Globalization;
using KVMPanel.Host.Core.Telemetry;
using KVMPanel.Host.Core.Usb;
using Microsoft.Win32;
using Contracts = KVMPanel.Host.Contracts;

namespace KVMPanel.Host.Core.Bclk;

/// <summary>C's BclkSettings: the range policy plus the automatic presets.</summary>
public struct BclkClockSettings
{
    public SitPolicy Policy;
    public BclkAutoConfig Automatic;
}

/// <summary>C's BclkView: the controller's cached state. Tick values come from the controller's clock.</summary>
public struct BclkControlView
{
    public BclkClockSettings Settings;
    public SitStatus Clock;
    public SitResult LastResult;
    public ulong CheckedMs;
    public double FchMhz;
    public uint LastTarget;
    public bool Busy, Monitoring, Armed, Automatic, Protection, LogFailed;
}

public sealed class BclkController : IDisposable
{
    public const ulong MonitorMs = 10000;
    public const string SettingsKeyPath = @"Software\KVMPanel\Telemetry";
    public const string SettingsValueName = "BclkParametersV1";
    private const int SettingsWords = 14;

    private enum Work { None, Read, Set, Up, Down, Auto }

    public static readonly BclkClockSettings Defaults = new()
    {
        Policy = new SitPolicy { Low = SitBclk.Min, High = SitBclk.Max, Step = SitBclk.Step, DelayMs = SitBclk.DelayMs, Ramp = true },
        Automatic = new BclkAutoConfig
        {
            Base = SitBclk.Base, Middle = 10050, High = 10100, LoadMiddle = 40, LoadHigh = 75, Hysteresis = 8,
            Temperature = 80, Power = 150, DwellSeconds = 20,
        },
    };

    private static readonly string[] RecoveryNames = ["none", "restored", "failed"];

    private readonly Func<CancellationToken, ISitPort?> openPort;
    private readonly Func<bool> localSession;
    private readonly string logDirectory;
    private readonly string settingsKeyPath;
    private readonly Func<ulong> ticks;
    private readonly Lock gate = new();
    private readonly AutoResetEvent notify = new(false);
    private readonly ManualResetEventSlim cancel = new(false);
    private readonly CancellationTokenSource closeSource = new();
    private BclkControlView view = new() { Settings = Defaults, FchMhz = double.NaN };
    private BclkReadings readings;
    private Thread? worker;
    private Work pending;
    private uint requested;
    private bool closing, disposed;
    private readonly Func<WaitHandle, int, bool> waitForWork;
    // Test hook state: wakes counts every notify signal; the worker records what it saw when it went idle.
    private ulong wakes, idleWakes, idleNow;
    private bool idle;
    private Func<bool>? abortStep;

    /// <param name="openPort">Called on the worker thread when C would call sit_windows_open; tests pass a simulated port.
    /// Null means an unsupported board; <see cref="SitPortOpenException"/> carries other provider errors.</param>
    /// <param name="localSession">host_local_session: whether this process belongs to the physical console.</param>
    /// <param name="logDirectory">Where BCLK.log goes; C uses %LOCALAPPDATA%\KVMPanel (<see cref="DefaultLogDirectory"/>).</param>
    public BclkController(Func<CancellationToken, ISitPort?> openPort, Func<bool> localSession, string logDirectory)
        : this(openPort, localSession, logDirectory, SettingsKeyPath, null)
    {
    }

    internal BclkController(Func<CancellationToken, ISitPort?> openPort, Func<bool> localSession, string logDirectory,
                            string settingsKeyPath, Func<ulong>? ticks, Func<WaitHandle, int, bool>? waitForWork = null)
    {
        this.openPort = openPort;
        this.localSession = localSession;
        this.logDirectory = logDirectory;
        this.settingsKeyPath = settingsKeyPath;
        this.ticks = ticks ?? (() => (ulong)Environment.TickCount64);
        this.waitForWork = waitForWork ?? ((handle, ms) => handle.WaitOne(ms));
    }

    /// <summary>%LOCALAPPDATA%\KVMPanel, or "" when LOCALAPPDATA is not set.</summary>
    public static string DefaultLogDirectory =>
        Environment.GetEnvironmentVariable("LOCALAPPDATA") is { Length: > 0 } local ? Path.Combine(local, "KVMPanel") : "";

    /// <summary>bclk_error_name: the stable identifier for a controller result.</summary>
    public static string ErrorName(SitError error) => SitBclk.ErrorName(error);

    public static string RecoveryName(SitRecovery recovery) =>
        (uint)recovery < (uint)RecoveryNames.Length ? RecoveryNames[(int)recovery] : "failed";

    internal BclkClockSettings LoadSettings()
    {
        try
        {
            using var key = Registry.CurrentUser.OpenSubKey(settingsKeyPath);
            if (key?.GetValue(SettingsValueName) is not byte[] bytes || key.GetValueKind(SettingsValueName) != RegistryValueKind.Binary ||
                bytes.Length != SettingsWords * 4)
                return Defaults;
            uint V(int i) => BitConverter.ToUInt32(bytes, i * 4);
            var data = new BclkClockSettings
            {
                Policy = new SitPolicy { Low = V(0), High = V(1), Step = V(2), DelayMs = V(3), Ramp = V(4) == 1 },
                Automatic = new BclkAutoConfig
                {
                    Base = V(5), Middle = V(6), High = V(7), LoadMiddle = V(8), LoadHigh = V(9), Hysteresis = V(10),
                    Temperature = V(11), Power = V(12), DwellSeconds = V(13),
                },
            };
            return SitBclk.PolicyValid(data.Policy) ? data : Defaults;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or System.Security.SecurityException)
        {
            return Defaults;
        }
    }

    private bool SaveSettings(in BclkClockSettings settings)
    {
        var p = settings.Policy;
        var a = settings.Automatic;
        uint[] values = [p.Low, p.High, p.Step, p.DelayMs, p.Ramp ? 1u : 0u, a.Base, a.Middle, a.High, a.LoadMiddle,
                         a.LoadHigh, a.Hysteresis, a.Temperature, a.Power, a.DwellSeconds];
        var bytes = new byte[values.Length * 4];
        for (int i = 0; i < values.Length; ++i)
            BitConverter.TryWriteBytes(bytes.AsSpan(i * 4), values[i]);
        try
        {
            using var key = Registry.CurrentUser.CreateSubKey(settingsKeyPath, writable: true);
            key.SetValue(SettingsValueName, bytes, RegistryValueKind.Binary);
            return true;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or System.Security.SecurityException)
        {
            return false;
        }
    }

    /// <summary>The log_action line, without writing it.</summary>
    internal static string FormatLog(DateTime utc, string source, uint target, in SitResult result)
    {
        var actual = result.Status.WordValid
            ? SitBclk.Mhz(result.Status.Word).ToString("F5", CultureInfo.InvariantCulture) : "unavailable";
        return string.Create(CultureInfo.InvariantCulture,
            $"{utc:yyyy'-'MM'-'dd'T'HH':'mm':'ss'.'fff}Z source={source} target={target / 100}.{target % 100:00} MHz " +
            $"readback={actual} result={ErrorName(result.Error)} ec={result.Status.EcStatus:X2} rollback={RecoveryName(result.Recovery)}\r\n");
    }

    /// <summary>Write the action result to the local diagnostic stream and its per-user history file.</summary>
    private bool LogAction(string source, uint target, in SitResult result)
    {
        var line = FormatLog(DateTime.UtcNow, source, target, result);
        if (line.Length >= 256)
            return false;
        BclkNative.OutputDebugString(line);
        if (string.IsNullOrEmpty(logDirectory))
            return false;
        try
        {
            Directory.CreateDirectory(logDirectory);
            using var file = new FileStream(Path.Combine(logDirectory, "BCLK.log"), FileMode.Append, FileAccess.Write,
                                            FileShare.ReadWrite);
            file.Write(System.Text.Encoding.ASCII.GetBytes(line));
            return true;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or ArgumentException or NotSupportedException)
        {
            return false;
        }
    }

    /// <summary>bclk_control_view: copy the current view without touching hardware.</summary>
    public BclkControlView Snapshot()
    {
        lock (gate)
            return view;
    }

    /// <summary>bclk_control_view mapped to the pipe record.</summary>
    public Contracts.BclkView View() => ToContract(Snapshot());

    internal static Contracts.BclkView ToContract(in BclkControlView v)
    {
        var p = v.Settings.Policy;
        var a = v.Settings.Automatic;
        var c = v.Clock;
        double mhz = c.WordValid ? SitBclk.Mhz(c.Word) : 0;
        return new Contracts.BclkView(
            Compiled: true,
            Supported: !(v.CheckedMs != 0 && c.Error == SitError.Unsupported),
            Settings: new Contracts.BclkSettings(
                new Contracts.BclkPolicy(p.Allowed, p.Ramp, p.Low, p.High, p.Step, p.DelayMs),
                new Contracts.BclkAuto(a.Base, a.Middle, a.High, a.LoadMiddle, a.LoadHigh, a.Hysteresis, a.Temperature,
                                       a.Power, a.DwellSeconds)),
            Clock: new Contracts.BclkClock(c.CmosValid, c.Eclk1, c.WriteRoute, c.IdValid, c.WordValid, c.DividerValid,
                                           (c.Id0 << 8) | c.Id1, c.EcStatus, c.Word, mhz != 0 ? mhz : null, ErrorName(c.Error)),
            LastError: ErrorName(v.LastResult.Error),
            LastRecovery: RecoveryName(v.LastResult.Recovery),
            CheckedMs: (long)v.CheckedMs,
            FchMhz: double.IsFinite(v.FchMhz) ? v.FchMhz : null,
            LastTarget: v.LastTarget,
            Busy: v.Busy, Monitoring: v.Monitoring, Armed: v.Armed, Automatic: v.Automatic, Protection: v.Protection,
            LogFailed: v.LogFailed);
    }

    /// <summary>bclk_control_host_status: format only cached, timestamped status for USB requests.</summary>
    public HostBclk HostStatus()
    {
        var snapshot = Snapshot();
        var clock = snapshot.Clock;
        ulong age = ticks() - snapshot.CheckedMs;
        bool fresh = snapshot.CheckedMs != 0 && age <= 3 * MonitorMs;
        return new HostBclk(
            State: snapshot.CheckedMs == 0 ? "not_sampled" : !fresh ? "stale" : ErrorName(clock.Error),
            AgeMs: snapshot.CheckedMs != 0 ? age : ulong.MaxValue,
            SitimeKhz: fresh && clock.WordValid ? (uint)(SitBclk.Mhz(clock.Word) * 1000 + 0.5) : 0,
            FchKhz: double.IsFinite(snapshot.FchMhz) ? (uint)(snapshot.FchMhz * 1000 + 0.5) : 0,
            ChipId: fresh && clock.IdValid ? (uint)((clock.Id0 << 8) | clock.Id1) : 0,
            CmosValid: fresh && clock.CmosValid,
            Eclk1: fresh && clock.Eclk1,
            Armed: snapshot.Armed && clock.Error != SitError.NotDividerMode,
            Automatic: snapshot.Automatic,
            Monitoring: snapshot.Monitoring,
            Busy: snapshot.Busy);
    }

    /// <summary>bclk_control_sample: publish samples already read by the collector.</summary>
    public void Sample(Sample sample)
    {
        var values = new BclkReadings
        {
            Load = double.NaN, Temperature = double.NaN, Power = double.NaN, SampledMs = ticks(),
        };
        double fch = double.NaN;
        foreach (var metric in sample.Metrics)
        {
            switch (metric.Id)
            {
                case "cpu.load": values.Load = metric.Value; break;
                case "cpu.tctl": values.Temperature = metric.Value; break;
                case "cpu.ppt": values.Power = metric.Value; break;
                case "cpu.bclk": fch = metric.Value; break;
            }
        }
        lock (gate)
        {
            readings = values;
            view.FchMhz = fch;
        }
    }

    private BclkReadings LatestReadings()
    {
        lock (gate)
            return readings;
    }

    private bool AbortBoost()
    {
        BclkAutoConfig config;
        BclkReadings snapshot;
        lock (gate)
        {
            config = view.Settings.Automatic;
            snapshot = readings;
        }
        return BclkAuto.Protected(config, snapshot, ticks(), false);
    }

    private bool Authorised(bool automatic)
    {
        lock (gate)
            return !closing && view.Armed && (!automatic || view.Automatic);
    }

    /// <summary>Wake the worker to re-check its schedule (tests advance a fake clock).</summary>
    internal void Wake()
    {
        lock (gate)
        {
            if (!disposed)
                Signal();
        }
    }

    /// <summary>True when the worker went idle at clock value <paramref name="now"/> and no signal has arrived since.</summary>
    internal bool IdleAt(ulong now)
    {
        lock (gate)
            return idle && idleWakes == wakes && idleNow == now;
    }

    /// <summary>Wake the worker. Call with the gate held.</summary>
    private void Signal()
    {
        ++wakes;
        notify.Set();
    }

    private SitError OpenPort(out ISitPort? port, out SitClock? clock)
    {
        port = null;
        clock = null;
        try
        {
            port = openPort(closeSource.Token);
        }
        catch (SitPortOpenException e)
        {
            return e.Error;
        }
        if (port is null)
            return SitError.Unsupported;
        clock = new SitClock(port, true) { Abort = () => cancel.IsSet || (abortStep?.Invoke() ?? false) };
        return SitError.Ok;
    }

    /// <summary>Serialize all hardware transactions and keep UI/HID reads on the cached snapshot.</summary>
    private void ClockWorker()
    {
        ISitPort? port = null;
        SitClock? clock = null;
        ulong nextRead = 0, lastChange = 0;
        uint expected = 0;
        bool isProtected = false, autoRunning = false;
        try
        {
            for (;;)
            {
                BclkControlView snapshot;
                Work work;
                uint request;
                ulong now;
                lock (gate)
                {
                    if (closing)
                        break;
                    now = ticks();
                    snapshot = view;
                    work = pending;
                    request = requested;
                    pending = Work.None;
                    if (!snapshot.Automatic)
                    {
                        autoRunning = false;
                    }
                    else if (!autoRunning)
                    {
                        autoRunning = true;
                        isProtected = false;
                        expected = snapshot.Clock.Word;
                        lastChange = now;
                    }
                    if (work == Work.None && (snapshot.Monitoring || snapshot.Automatic) && now >= nextRead)
                        work = snapshot.Automatic ? Work.Auto : Work.Read;
                    view.Busy = work != Work.None;
                    if (work != Work.None)
                    {
                        cancel.Reset();
                        idle = false;
                    }
                    else
                    {
                        // Every signal so far is reflected in this decision; drop it so the wait blocks.
                        notify.Reset();
                        idle = true;
                        idleNow = now;
                        idleWakes = wakes;
                    }
                }

                if (work == Work.None)
                {
                    int wait = snapshot.Monitoring || snapshot.Automatic
                        ? (int)Math.Min(nextRead > now ? nextRead - now : 0, int.MaxValue) : Timeout.Infinite;
                    waitForWork(notify, wait);
                    continue;
                }

                var provider = port is not null ? SitError.Ok : OpenPort(out port, out clock);
                var status = new SitStatus { Error = provider };
                uint target = 0;
                bool automaticFault = false, disarm = false, attempted = false, logFailed = false;
                var result = new SitResult();
                var policy = snapshot.Settings.Policy;
                policy.Allowed = snapshot.Armed;
                var autoConfig = snapshot.Settings.Automatic;

                if (provider == SitError.Ok && work != Work.Set)
                    status = SitBclk.Probe(clock!);
                if (work == Work.Set)
                {
                    target = request;
                }
                else if (work is Work.Up or Work.Down)
                {
                    if (status.WordValid)
                    {
                        uint raw = SitBclk.Raw(status.Word);
                        target = work == Work.Up ? raw + policy.Step : raw > policy.Step ? raw - policy.Step : 0;
                    }
                }
                else if (work == Work.Auto && status.Error == SitError.NotDividerMode)
                {
                    automaticFault = true;
                }
                else if (work == Work.Auto)
                {
                    var values = LatestReadings();
                    isProtected = BclkAuto.Protected(autoConfig, values, ticks(), isProtected);
                    if (!status.WordValid || status.Word != expected || !status.WriteRoute || !status.IdValid)
                    {
                        automaticFault = true;
                        target = autoConfig.Base;
                    }
                    else
                    {
                        target = BclkAuto.Target(autoConfig, values, isProtected, SitBclk.Raw(status.Word),
                                                 ticks() - lastChange);
                    }
                    if (isProtected || automaticFault)
                        policy.Ramp = false;
                }

                if (target != 0 || work is Work.Up or Work.Down)
                {
                    attempted = true;
                    if (provider != SitError.Ok || target == 0)
                    {
                        result.Error = target != 0 ? provider : status.Error != SitError.Ok ? status.Error : SitError.Range;
                        result.Status = status;
                    }
                    else if (!Authorised(work == Work.Auto))
                    {
                        result.Error = SitError.Cancelled;
                        result.Status = status;
                    }
                    else
                    {
                        if (work == Work.Auto && target != autoConfig.Base)
                            abortStep = AbortBoost;
                        result = Set(clock, policy, target);
                        abortStep = null;
                        if (!result.Status.IdValid && result.Error == SitError.Range)
                            result.Status = status;
                    }
                    var source = automaticFault ? "auto-readback-fallback" : work == Work.Auto ? "auto" : "local";
                    logFailed = !LogAction(source, target, result);
                    status = result.Status;
                    status.Error = result.Error;
                    disarm = result.Recovery == SitRecovery.RestoreFailed;
                    if (work == Work.Auto && !automaticFault && !disarm && result.Error != SitError.Ok &&
                        result.Error != SitError.NotDividerMode && target != autoConfig.Base && Authorised(true))
                    {
                        automaticFault = true;
                        policy.Ramp = false;
                        target = autoConfig.Base;
                        result = Set(clock, policy, target);
                        logFailed |= !LogAction("auto-fallback", target, result);
                        status = result.Status;
                        status.Error = result.Error;
                        disarm |= result.Recovery == SitRecovery.RestoreFailed;
                    }
                    if (work == Work.Auto && result.Error == SitError.Ok)
                    {
                        expected = result.Status.Word;
                        lastChange = ticks();
                    }
                    if (work == Work.Auto && result.Error != SitError.Ok)
                        automaticFault = true;
                }

                lock (gate)
                {
                    view.Clock = status;
                    view.CheckedMs = ticks();
                    view.Busy = pending != Work.None;
                    if (attempted)
                    {
                        view.LastResult = result;
                        view.LastTarget = target;
                        view.LogFailed = logFailed;
                    }
                    if (automaticFault || disarm)
                    {
                        view.Automatic = false;
                        autoRunning = false;
                    }
                    if (disarm)
                        view.Armed = false;
                    if (provider == SitError.Unsupported)
                        view.Monitoring = false;
                    view.Protection = view.Automatic && isProtected;
                    nextRead = view.CheckedMs + (view.Automatic ? BclkAuto.PollMs : MonitorMs);
                }
            }
        }
        finally
        {
            port?.Dispose();
        }

        // C calls sit_set on the zeroed clock when no provider is open; that returns unsupported at once.
        static SitResult Set(SitClock? clock, in SitPolicy policy, uint target) =>
            clock is null ? new SitResult { Error = SitError.Unsupported } : SitBclk.Set(clock, policy, target);
    }

    /// <summary>bclk_control_start: start the worker without opening any low-level providers.</summary>
    public bool Start()
    {
        lock (gate)
        {
            if (worker is not null || closing)
                return worker is not null;
            view.Settings = LoadSettings();
            view.FchMhz = double.NaN;
            worker = new Thread(ClockWorker) { IsBackground = true, Name = "KVMPanel BCLK" };
        }
        worker.Start();
        return true;
    }

    /// <summary>bclk_control_close: cancel pending changes and wait for an active operation to finish recovery.</summary>
    public void Dispose()
    {
        Thread? thread;
        lock (gate)
        {
            if (disposed)
                return;
            disposed = closing = true;
            view.Armed = view.Automatic = false;
            cancel.Set();
            closeSource.Cancel();
            Signal();
            thread = worker;
        }
        thread?.Join();
        notify.Dispose();
        cancel.Dispose();
        closeSource.Dispose();
    }

    /// <summary>bclk_control_monitor: enable or stop read-only monitoring for this session.</summary>
    public bool Monitor(bool enable)
    {
        lock (gate)
        {
            bool ready = worker is not null && !closing && (!enable || !view.Busy);
            if (ready)
            {
                view.Monitoring = enable;
                if (enable)
                    pending = Work.Read;
                view.Busy |= enable;
                Signal();
            }
            return ready;
        }
    }

    /// <summary>bclk_control_configure: save numeric preferences and apply session-only write and automatic permissions.
    /// Returns null when accepted, else the bclk_error_name.</summary>
    public string? Configure(Contracts.BclkSettings settings, bool arm, bool automatic)
    {
        var p = settings.Policy;
        var a = settings.Automatic;
        var error = Configure(new BclkClockSettings
        {
            Policy = new SitPolicy { Allowed = p.Allowed, Ramp = p.Ramp, Low = p.Low, High = p.High, Step = p.Step, DelayMs = p.DelayMs },
            Automatic = new BclkAutoConfig
            {
                Base = a.Base, Middle = a.Middle, High = a.High, LoadMiddle = a.LoadMiddle, LoadHigh = a.LoadHigh,
                Hysteresis = a.Hysteresis, Temperature = a.Temperature, Power = a.Power, DwellSeconds = a.DwellSeconds,
            },
        }, arm, automatic);
        return error == SitError.Ok ? null : ErrorName(error);
    }

    public SitError Configure(in BclkClockSettings settings, bool arm, bool automatic)
    {
        if (!SitBclk.PolicyValid(settings.Policy) ||
            (automatic && (!arm || !BclkAuto.Valid(settings.Automatic, settings.Policy))))
            return SitError.Range;
        lock (gate)
        {
            var error = SitError.Ok;
            if (view.Busy || worker is null || closing)
                error = SitError.Busy;
            else if (arm && !localSession())
                error = SitError.Disabled;
            else if (arm && !view.Clock.WriteRoute)
                error = SitError.Eclk;
            else if (arm && !view.Clock.IdValid)
                error = SitError.Id;
            else if (arm && view.Clock.Error == SitError.NotDividerMode)
                error = SitError.NotDividerMode;
            else if (automatic && !view.Clock.WordValid)
                error = SitError.Window;
            else if (!SaveSettings(settings))
                error = SitError.Io;
            else
            {
                view.Settings = settings;
                view.Settings.Policy.Allowed = false;
                view.Armed = arm;
                if (automatic && !view.Automatic)
                    pending = Work.Read;
                view.Automatic = automatic;
                view.Protection &= automatic;
                Signal();
            }
            return error;
        }
    }

    /// <summary>bclk_control_disarm: revoke local write and automatic permissions immediately.</summary>
    public void Disarm()
    {
        lock (gate)
        {
            if (disposed)
                return;
            view.Armed = view.Automatic = view.Protection = false;
            cancel.Set();
            Signal();
        }
    }

    /// <summary>bclk_control_request: queue a local action ("set", "raise" or "lower") for the clock worker.
    /// Returns null when queued, else the bclk_error_name.</summary>
    public string? Request(string action, uint target)
    {
        var work = action switch
        {
            "set" => Work.Set,
            "raise" => Work.Up,
            "lower" => Work.Down,
            _ => throw new ArgumentOutOfRangeException(nameof(action), action, "Expected set, raise or lower."),
        };
        lock (gate)
        {
            var error = SitError.Ok;
            if (view.Clock.Error == SitError.NotDividerMode)
                error = SitError.NotDividerMode;
            else if (!view.Armed || !localSession())
                error = SitError.Disabled;
            else if (view.Busy || worker is null || closing)
                error = SitError.Busy;
            else if (work == Work.Set && (target < view.Settings.Policy.Low || target > view.Settings.Policy.High))
                error = SitError.Range;
            else
            {
                requested = target;
                pending = work;
                view.Automatic = view.Protection = false;
                view.Busy = true;
                Signal();
            }
            return error == SitError.Ok ? null : ErrorName(error);
        }
    }
}
