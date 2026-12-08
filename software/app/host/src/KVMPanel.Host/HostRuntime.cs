// Port of the running part of pc-telemetry main.c: sample_worker, save_options' wake-ups, the tray tip,
// and the glue the C code spread over window messages, now served to the window over the named pipe.

using System.Diagnostics;
using System.Text.Json;
using System.Text.Json.Nodes;
using KVMPanel.Host.Contracts;
#if KVMPANEL_BCLK_CONTROL
using KVMPanel.Host.Core.Bclk;
#endif
using KVMPanel.Host.Core.Pipe;
using KVMPanel.Host.Core.Services;
using KVMPanel.Host.Core.Settings;
using KVMPanel.Host.Core.Telemetry;
using KVMPanel.Host.Core.Usb;

namespace KVMPanel.Host;

internal sealed class HostRuntime : IHostContext, IPipeHandler, ITrayOwner, IDisposable
{
    private static readonly ContractsJsonContext Json = ContractsJsonContext.Default;

    private readonly SettingsStore settings = new();
    private readonly AutoResetEvent wake = new(false), sampleReady = new(false);
    private readonly CancellationTokenSource stopping = new();
    private readonly Lock sampleGate = new();
    private readonly Sample latest = new();
    private readonly LocalLlm llm = new();
    private readonly AiQuota quota = new();
    private readonly Media media = new();
    private readonly ApplicationsSource applications = new();
    private readonly UsbService usb;
    private readonly PipeServer pipe;
    private Thread? sampler, ticker;
    private Task? serving;
    private uint sampleGeneration;
    private ulong sampleNumber;
    private volatile SamplingStatus sampling = new(0, 0, 0, 0, false, false);
    private volatile bool samplerFailed;
#if KVMPANEL_BCLK_CONTROL
    private readonly BclkController bclk = new(ct => WindowsSitPort.Open(WindowsSitPort.Board(), ct), HostDesktop.LocalSession,
                                               BclkController.DefaultLogDirectory);
#endif

    public HostRuntime()
    {
        usb = new UsbService(this);
        pipe = new PipeServer(this, PipeProtocol.PipeName, () => StatusEvent());
        settings.Changed += _ =>
        {
            wake.Set();
            usb.Wake();
        };
        usb.UpdateChanged += progress =>
            pipe.Broadcast(new PipeEvent(PipeProtocol.Events.Update, JsonSerializer.SerializeToElement(progress, Json.UpdateProgress)));
        usb.BoardReconnected += _ => pipe.Broadcast(StatusEvent());
    }

    public void Start()
    {
#if KVMPANEL_BCLK_CONTROL
        bclk.Start();
#endif
        llm.Start();
        quota.Start();
        media.Start();
        applications.Start();
        sampler = new Thread(SampleLoop) { IsBackground = true, Name = "sample" };
        sampler.Start();
        usb.Start();
        serving = pipe.RunAsync();
        ticker = new Thread(TickLoop) { IsBackground = true, Name = "status" };
        ticker.Start();
    }

    public void Dispose()
    {
        stopping.Cancel();
        wake.Set();
        pipe.Dispose();
        usb.Stop();
        sampler?.Join();
        ticker?.Join();
        try { serving?.Wait(TimeSpan.FromSeconds(2)); }
        catch (AggregateException) { }
        applications.Dispose();
        media.Dispose();
        quota.Dispose();
        llm.Dispose();
        usb.Dispose();
#if KVMPANEL_BCLK_CONTROL
        bclk.Dispose();      // bclk_control_close: cancels and waits for recovery
#endif
        wake.Dispose();
        sampleReady.Dispose();
        stopping.Dispose();
    }

    // ---- sampling (sample_worker) ----

    /// <summary>Sample independently of USB transfer speed.</summary>
    private void SampleLoop()
    {
        TelemetrySources? sources = null;
        try
        {
            try { sources = new TelemetrySources(); }
            catch (Exception)
            {
                samplerFailed = true;
                Tray.Refresh();
                return;
            }
            var sample = new Sample();
            var clock = Stopwatch.StartNew();
            while (!stopping.IsCancellationRequested)
            {
                var current = settings.Current;
                var generation = settings.Generation;
                var started = clock.ElapsedMilliseconds;
                sources.Read(sample, (Groups)current.Groups);
#if KVMPANEL_BCLK_CONTROL
                bclk.Sample(sample);
#endif
                lock (sampleGate)
                {
                    latest.CopyMetricsFrom(sample);
                    sampleGeneration = generation;
                    ++sampleNumber;
                }
                sampleReady.Set();
                sampling = new SamplingStatus(sample.Count, (int)sample.Available, (int)sample.Hotspots, (int)sample.Junctions,
                                              sample.HotspotAccessDenied, sample.RyzenAccessDenied);
                Tray.Refresh();
                var elapsed = clock.ElapsedMilliseconds - started;
                wake.WaitOne(elapsed < current.IntervalMs ? (int)(current.IntervalMs - elapsed) : 0);
            }
        }
        finally
        {
            sources?.Dispose();
        }
    }

    // ---- IHostContext (for the USB thread) ----

    public HostLinkSettings Settings
    {
        get
        {
            var current = settings.Current;
            return new HostLinkSettings(current.IntervalMs, current.AllowClipboard, current.CaptureMonitor, settings.Generation);
        }
    }

    public WaitHandle SampleReady => sampleReady;

    public ulong TryCopyLatest(Sample target, uint generation, ulong lastSent)
    {
        lock (sampleGate)
        {
            if (sampleGeneration != generation || sampleNumber == lastSent || sampleNumber == 0)
                return 0;
            target.CopyMetricsFrom(latest);
            return sampleNumber;
        }
    }

#if KVMPANEL_BCLK_CONTROL
    public HostBclk Bclk() => bclk.HostStatus();
#else
    public HostBclk Bclk() => HostBclk.None;
#endif
    public JsonNode? Quota() => quota.Snapshot();
    public JsonNode? Applications() => applications.Snapshot();
    public JsonNode? Media() => media.Snapshot();
    public JsonNode? Llm() => llm.Snapshot();
    public void MediaAction(string action) => media.Action(action);
    public void LlmAction(string action) => llm.Action(action);

    // ---- status ----

    private void TickLoop()
    {
        while (!stopping.Token.WaitHandle.WaitOne(1000))
        {
            if (pipe.ClientCount > 0)
                pipe.Broadcast(StatusEvent());
        }
    }

    private PipeEvent StatusEvent() =>
        new(PipeProtocol.Events.Status, JsonSerializer.SerializeToElement(Status(), Json.Status));

    private Status Status() =>
        new(new UsbStatus(usb.Connected, usb.Peer), sampling, LlmStatusOf(llm.Snapshot()), QuotaOf(quota.Snapshot()),
            usb.Board, usb.Update, BclkSummary());

#if KVMPANEL_BCLK_CONTROL
    private BclkSummary BclkSummary()
    {
        var view = bclk.View();
        return new BclkSummary(true, view.Supported, bclk.HostStatus().State, view.Clock.Mhz, view.Armed, view.Automatic);
    }
#else
    private static BclkSummary BclkSummary() => new(false, false, null, null, false, false);
#endif

    private static LlmStatus LlmStatusOf(JsonObject? card)
    {
        if (card is null)
            return new LlmStatus("offline", null, null, false, null);
        return new LlmStatus(Text(card, "state") ?? "offline", Text(card, "model"), Text(card, "next_model"),
                             card["can_start"] is JsonValue start && start.TryGetValue<bool>(out var can) && can,
                             Number(card, "load_percent"));
    }

    private static IReadOnlyList<QuotaWindow> QuotaOf(JsonNode? snapshot)
    {
        if (snapshot is not JsonArray array)
            return [];
        var windows = new List<QuotaWindow>(array.Count);
        foreach (var item in array)
        {
            if (item is not JsonObject window)
                continue;
            windows.Add(new QuotaWindow(Text(window, "provider") ?? "", Text(window, "label") ?? "", Number(window, "used_percent"),
                                        (long?)Number(window, "reset_at"), (long?)Number(window, "observed_at")));
        }
        return windows;
    }

    private static string? Text(JsonObject node, string key) =>
        node[key] is JsonValue value && value.TryGetValue<string>(out var text) ? text : null;

    private static double? Number(JsonObject node, string key) =>
        node[key] is JsonValue value && value.TryGetValue<double>(out var number) ? number : null;

    // ---- tray ----

    public string Tip()
    {
        if (samplerFailed)
            return "KVMPanel 遥测 · 采集器初始化失败";
        return $"KVMPanel 遥测 · {sampling.Available} 项 · USB {(usb.Connected ? "已连接" : "未连接")}";
    }

#if KVMPANEL_BCLK_CONTROL
    private const int BclkSettingsItem = 100, BclkUpItem = 101, BclkDownItem = 102, BclkBaseItem = 103, BclkStopItem = 104;

    // The old tray's BCLK quick items; + / − / 100 MHz only while armed and idle, 急停 always.
    public IReadOnlyList<TrayItem> ExtraItems()
    {
        var view = bclk.View();
        var canSet = view.Armed && !view.Busy;
        return [new(BclkSettingsItem, "BCLK 设置"), new(BclkUpItem, "BCLK +", canSet), new(BclkDownItem, "BCLK −", canSet),
                new(BclkBaseItem, "BCLK 回到 100 MHz", canSet), new(BclkStopItem, "BCLK 急停")];
    }

    public void Command(int id)
    {
        switch (id)
        {
            case BclkSettingsItem: OpenWindow(); break;
            case BclkUpItem: bclk.Request("raise", 0); break;
            case BclkDownItem: bclk.Request("lower", 0); break;
            case BclkBaseItem: bclk.Request("set", SitBclk.Base); break;
            case BclkStopItem: bclk.Disarm(); break;
        }
    }
#else
    public IReadOnlyList<TrayItem> ExtraItems() => [];

    public void Command(int id) { }
#endif

    public void OpenWindow()
    {
        var path = Path.Combine(AppContext.BaseDirectory, "KVMPanel.App.exe");
        if (File.Exists(path))
            Process.Start(new ProcessStartInfo(path) { UseShellExecute = true })?.Dispose();
    }

    // ---- pipe requests ----

    public async Task<JsonElement?> HandleAsync(string method, JsonElement? parameters, CancellationToken ct)
    {
        switch (method)
        {
            case PipeProtocol.Methods.SettingsGet:
                return JsonSerializer.SerializeToElement(settings.Current, Json.HostSettings);
            case PipeProtocol.Methods.SettingsSet:
            {
                var wanted = Parse(parameters, Json.HostSettings);
                if (SettingsStore.Validate(wanted) is { } problem)
                    throw new PipeException(PipeProtocol.Errors.BadParams, problem);
                try { return JsonSerializer.SerializeToElement(settings.Save(wanted), Json.HostSettings); }
                catch (SettingsException ex) { throw new PipeException(PipeProtocol.Errors.Failed, ex.Message); }
            }
            case PipeProtocol.Methods.DisplaysList:
                return JsonSerializer.SerializeToElement(Displays(), Json.DisplayInfoArray);
            case PipeProtocol.Methods.LlmModels:
                return JsonSerializer.SerializeToElement(await Task.Run(llm.Models, ct).ConfigureAwait(false), Json.StringArray);
            case PipeProtocol.Methods.LlmAction:
            {
                var action = Parse(parameters, Json.LlmActionParams).Action;
                if (action is not ("start" or "load"))
                    throw new PipeException(PipeProtocol.Errors.BadParams, "请求参数无效。");
                llm.Action(action);
                return null;
            }
            case PipeProtocol.Methods.BoardCall:
            {
                var call = Parse(parameters, Json.BoardCallParams);
                var body = call.Params is { ValueKind: JsonValueKind.Object } p ? JsonObject.Create(p) : null;
                var reply = await usb.BoardCallAsync(call.Method, body, ct).ConfigureAwait(false);
                using var document = JsonDocument.Parse(reply.ToJsonString());
                return document.RootElement.Clone();
            }
            case PipeProtocol.Methods.BoardLogout:
                usb.BoardLogout();
                return null;
            case PipeProtocol.Methods.UpdateStart:
            {
                var start = Parse(parameters, Json.UpdateStartParams);
                if (usb.Update.Running)
                    throw new PipeException(PipeProtocol.Errors.Busy, "升级正在进行。");
                usb.StartUpdate(start.Path, start.Username, start.Password);
                return null;
            }
            case PipeProtocol.Methods.UpdateCancel:
                usb.CancelUpdate();
                return null;
            case PipeProtocol.Methods.BclkGet:
            case PipeProtocol.Methods.BclkConfigure:
            case PipeProtocol.Methods.BclkAction:
                return Bclk(method, parameters);
            case PipeProtocol.Methods.AppQuit:
                Tray.Quit();
                return null;
            default:
                throw new PipeException(PipeProtocol.Errors.UnknownMethod, "未知请求。");
        }
    }

    private static T Parse<T>(JsonElement? parameters, System.Text.Json.Serialization.Metadata.JsonTypeInfo<T> type) =>
        parameters is { } element && element.Deserialize(type) is { } value
            ? value
            : throw new PipeException(PipeProtocol.Errors.BadParams, "请求参数无效。");

#if KVMPANEL_BCLK_CONTROL
    private JsonElement? Bclk(string method, JsonElement? parameters)
    {
        string? error;
        switch (method)
        {
            case PipeProtocol.Methods.BclkGet:
                return JsonSerializer.SerializeToElement(bclk.View(), Json.BclkView);
            case PipeProtocol.Methods.BclkConfigure:
            {
                var configure = Parse(parameters, Json.BclkConfigureParams);
                error = bclk.Configure(configure.Settings, configure.Arm, configure.Automatic);
                break;
            }
            default:
            {
                var action = Parse(parameters, Json.BclkActionParams);
                switch (action.Action)
                {
                    case "set" or "raise" or "lower":
                        error = bclk.Request(action.Action, action.Target ?? 0);
                        break;
                    case "monitor_on" or "monitor_off":
                        error = bclk.Monitor(action.Action == "monitor_on") ? null : "busy";
                        break;
                    case "stop" or "disarm":
                        bclk.Disarm();
                        error = null;
                        break;
                    default:
                        throw new PipeException(PipeProtocol.Errors.BadParams, "请求参数无效。");
                }
                break;
            }
        }
        // The window maps the controller's error names to its Chinese text, as bclk_ui.c did.
        if (error is not null)
            throw new PipeException(error, error);
        return JsonSerializer.SerializeToElement(bclk.View(), Json.BclkView);
    }
#else
    private static JsonElement? Bclk(string method, JsonElement? parameters) =>
        throw new PipeException(PipeProtocol.Errors.Unavailable, "这个版本没有编入 BCLK 控制。");
#endif

    private static DisplayInfo[] Displays() => [.. HostDesktop.Displays()];
}
