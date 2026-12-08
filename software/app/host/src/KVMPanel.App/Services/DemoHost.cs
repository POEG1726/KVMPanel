using System.Text.Json;
using System.Text.Json.Nodes;
using KVMPanel.Host.Contracts;
using KVMPanel.Host.Contracts.Board;

namespace KVMPanel.App.Services;

/// <summary>
/// "--demo": an in-process fake host for looking at the window without a board. Fixed status, settings kept in memory,
/// a fake board with login (factory password "admin" asks for a change), fake update progress and a fake BCLK view.
/// Nothing here touches hardware.
/// </summary>
public sealed class DemoHost : IHostClient
{
    private static ContractsJsonContext Json => ContractsJsonContext.Default;
    private readonly object gate = new();
    private Timer? ticker, updater;
    private HostSettings settings = new(1000, 0xFF, false, "", "pwsh -NoProfile -ExecutionPolicy Bypass -File \"D:\\Basalt\\basalt-ctl.ps1\" start", "qwen3-8b");
    private LlmStatus llm = new("unloaded", null, "qwen3-8b", true, null);
    private bool loggedIn, changed;
    private int reconnected;
    private bool reconnecting;
    private JsonObject config = (JsonObject)JsonNode.Parse(DemoConfig)!;
    private JsonObject applied;
    private UpdateProgress update = new(false, "idle", 0, "", null, false, false);
    private int updateStep;
    private BclkView bclk;

    public DemoHost()
    {
        applied = (JsonObject)config["usb"]!.DeepClone();
        var policy = new BclkPolicy(false, true, 9500, 10500, 10, 100);
        var automatic = new BclkAuto(10000, 10200, 10400, 40, 80, 10, 90, 200, 10);
        bclk = new BclkView(true, true, new BclkSettings(policy, automatic),
            new BclkClock(true, true, true, true, true, true, 0x0B04, 0, 0x0CCCCCCD, 100.0, "ok"),
            "ok", "none", 1234, 99.982, 0, false, true, false, false, false, false);
    }

    public bool IsConnected { get; private set; }
    public event Action<bool>? ConnectionChanged;
    public event Action<Status>? StatusReceived;
    public event Action<UpdateProgress>? UpdateReceived;

    public void Start()
    {
        ticker = new Timer(_ =>
        {
            if (!IsConnected)
            {
                IsConnected = true;
                ConnectionChanged?.Invoke(true);
            }
            StatusReceived?.Invoke(Snapshot());
        }, null, 150, 1000);
    }

    private Status Snapshot()
    {
        lock (gate)
        {
            var now = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
            return new Status(
                new UsbStatus(true, true),
                new SamplingStatus(212, 187, 1, 1, false, false),
                llm,
                [
                    new QuotaWindow("codex", "5 小时", 42, now + 2 * 3600, now - 60),
                    new QuotaWindow("codex", "每周", 18, now + 4 * 86400, now - 60),
                    new QuotaWindow("claude", "5 小时", 67, now + 3600, now - 120),
                    new QuotaWindow("claude", "每周", 31, now + 5 * 86400, now - 120),
                ],
                new BoardStatus(loggedIn, false, reconnecting, reconnected),
                update,
                new BclkSummary(bclk.Compiled, bclk.Supported, bclk.Busy ? "busy" : "idle", bclk.Clock.Mhz, bclk.Armed, bclk.Automatic));
        }
    }

    private void Push() => StatusReceived?.Invoke(Snapshot());

    public async Task<JsonElement?> CallAsync(string method, JsonElement? parameters, CancellationToken ct = default)
    {
        await Task.Delay(method == PipeProtocol.Methods.BoardCall ? 250 : 30, ct);
        if (!IsConnected) throw new HostException(PipeProtocol.Errors.Unavailable, "后台未运行。");
        lock (gate)
        {
            switch (method)
            {
                case PipeProtocol.Methods.SettingsGet:
                    return Session.Element(settings, Json.HostSettings);
                case PipeProtocol.Methods.SettingsSet:
                {
                    var next = parameters?.Deserialize(Json.HostSettings) ?? throw Bad();
                    if (next.IntervalMs is < 250 or > 60000 || next.Groups > 0xFF) throw Bad();
                    settings = next;
                    return Session.Element(settings, Json.HostSettings);
                }
                case PipeProtocol.Methods.DisplaysList:
                    return Session.Element<DisplayInfo[]>(
                    [
                        new(@"\\?\DISPLAY#AUS27A1#1", "ASUS PA27", 0, 0, 2560, 1440, 125, true),
                        new(@"\\?\DISPLAY#KVM0001#2", "KVMPanel 副屏", 2560, 0, 3640, 1920, 100, false),
                    ], Json.DisplayInfoArray);
                case PipeProtocol.Methods.LlmModels:
                    return Session.Element<string[]>(["qwen3-8b", "qwen3-30b-a3b", "gemma-3-12b"], Json.StringArray);
                case PipeProtocol.Methods.LlmAction:
                    llm = llm with { State = "idle", Model = settings.BasaltModel.Length > 0 ? settings.BasaltModel : "qwen3-8b", NextModel = null };
                    return null;
                case PipeProtocol.Methods.BoardCall:
                {
                    var call = parameters?.Deserialize(Json.BoardCallParams) ?? throw Bad();
                    var args = call.Params is { } p ? JsonNode.Parse(p.GetRawText()) : null;
                    return JsonDocument.Parse(Board(call.Method, args).ToJsonString()).RootElement.Clone();
                }
                case PipeProtocol.Methods.BoardLogout:
                    loggedIn = false;
                    return null;
                case PipeProtocol.Methods.UpdateStart:
                {
                    if (update.Running) throw new HostException(PipeProtocol.Errors.Busy, "升级正在进行。");
                    updateStep = 0;
                    update = new UpdateProgress(true, "digest", 0, "", null, false, false);
                    updater = new Timer(_ => StepUpdate(), null, 200, 200);
                    return null;
                }
                case PipeProtocol.Methods.UpdateCancel:
                    if (update.Running && updateStep < 40) Finish(update with { Running = false, Stage = "cancelled", Message = "已取消 USB 升级。" });
                    return null;
                case PipeProtocol.Methods.BclkGet:
                    return Session.Element(bclk, Json.BclkView);
                case PipeProtocol.Methods.BclkConfigure:
                {
                    var c = parameters?.Deserialize(Json.BclkConfigureParams) ?? throw Bad();
                    bclk = bclk with { Settings = c.Settings, Armed = c.Arm, Automatic = c.Automatic };
                    return Session.Element(bclk, Json.BclkView);
                }
                case PipeProtocol.Methods.BclkAction:
                {
                    var a = parameters?.Deserialize(Json.BclkActionParams) ?? throw Bad();
                    bclk = a.Action switch
                    {
                        "monitor_on" => bclk with { Monitoring = true },
                        "monitor_off" => bclk with { Monitoring = false },
                        "disarm" or "stop" => bclk with { Armed = false, Automatic = false },
                        "set" when bclk.Armed && a.Target is { } t => bclk with { LastTarget = t, Clock = bclk.Clock with { Mhz = t / 100.0 } },
                        "set" => throw new HostException("write_disabled", "write_disabled"),
                        _ => bclk,
                    };
                    return Session.Element(bclk, Json.BclkView);
                }
                case PipeProtocol.Methods.AppQuit:
                    return null;
                default:
                    throw new HostException(PipeProtocol.Errors.UnknownMethod, "未知请求。");
            }
        }
    }

    private static HostException Bad() => new(PipeProtocol.Errors.BadParams, "参数无效。");

    private static JsonNode Fail(string error) => new JsonObject { ["ok"] = false, ["error"] = error };

    private JsonNode ConfigReply() => new JsonObject
    {
        ["ok"] = true,
        ["data"] = new JsonObject
        {
            ["config"] = config.DeepClone(),
            ["applied_usb"] = applied.DeepClone(),
            ["budget"] = new JsonObject { ["in"] = 4, ["out"] = 3 },
            ["microphone_report"] = new JsonObject { ["effective_strength"] = 55, ["raw_only"] = false, ["postfilter_supported"] = true },
        },
    };

    private JsonNode Board(string method, JsonNode? args)
    {
        switch (method)
        {
            case "auth.login":
                if (BoardJson.String(BoardJson.Item(args, "password")) is not { Length: > 0 } password) return Fail("invalid_credentials");
                if (password == "admin" && !changed) return Fail("password_change_required");
                loggedIn = true;
                return ConfigReply();
            case "auth.password":
                changed = loggedIn = true;
                return ConfigReply();
        }
        if (!loggedIn) return Fail("auth_required");
        switch (method)
        {
            case "config.get":
                return ConfigReply();
            case "config.patch":
                if (BoardJson.Item(args, "patch") is JsonObject patch) Merge(config, patch);
                return ConfigReply();
            case "usb.apply":
                reconnecting = true;
                _ = Task.Delay(1500).ContinueWith(_ =>
                {
                    lock (gate)
                    {
                        applied = (JsonObject)config["usb"]!.DeepClone();
                        reconnecting = false;
                        reconnected++;
                    }
                    Push();
                }, TaskScheduler.Default);
                return new JsonObject { ["ok"] = true, ["data"] = new JsonObject() };
            default:
                return Fail("unknown_method");
        }
    }

    private static void Merge(JsonObject target, JsonObject patch)
    {
        foreach (var (key, value) in patch.ToList())
        {
            if (value is null) target.Remove(key);
            else if (value is JsonObject inner && target[key] is JsonObject existing) Merge(existing, inner);
            else target[key] = value.DeepClone();
        }
    }

    private static readonly (string Stage, int Steps)[] Stages =
        [("digest", 6), ("authorize", 3), ("connect", 3), ("upload", 20), ("verify", 4), ("install", 6), ("restore", 4)];

    private void StepUpdate()
    {
        lock (gate)
        {
            if (!update.Running) return;
            var step = ++updateStep;
            foreach (var (stage, steps) in Stages)
            {
                if (step <= steps)
                {
                    update = update with { Stage = stage, Percent = stage is "digest" or "upload" ? step * 100 / steps : update.Percent };
                    UpdateReceived?.Invoke(update);
                    return;
                }
                step -= steps;
            }
            Finish(update with { Running = false, Stage = "done", Percent = 100, Stc = "板端版本 2026.12.08-demo" });
        }
    }

    private void Finish(UpdateProgress done)
    {
        updater?.Dispose();
        updater = null;
        update = done;
        UpdateReceived?.Invoke(update);
    }

    public ValueTask DisposeAsync()
    {
        ticker?.Dispose();
        updater?.Dispose();
        return ValueTask.CompletedTask;
    }

    private const string DemoConfig =
        "{\"panel\":{\"brightness\":80,\"offline_sleep_min\":15,\"orientation\":\"normal\",\"language\":\"zh\"," +
        "\"pages\":[\"home\",\"ai\",\"apps\",\"media\"],\"start_page\":\"home\",\"thresholds\":{\"cpu.temp\":85,\"gpu.hotspot\":95}," +
        "\"hidden_metrics\":[\"net.wifi.rx\"]},\"function_key\":{\"short\":\"toggle_settings\",\"long\":\"toggle_screen\"}," +
        "\"usb\":{\"net_mode\":\"ncm\",\"keyboard\":true,\"mouse_rel\":true,\"mouse_abs\":true,\"mouse_merge\":false,\"storage\":true," +
        "\"net\":true,\"acm\":false,\"telemetry\":true,\"microphone\":true},\"kvm\":{\"enabled\":true}," +
        "\"microphone\":{\"directional\":true,\"denoise_auto\":true,\"denoise_strength\":40,\"layout\":\"key4\",\"postfilter\":\"wiener\"}}";
}
