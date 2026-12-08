// Port of pc-telemetry local_llm.c and local_llm.h: the Basalt card for the Dashboard.

using System.Net;
using System.Net.Http.Headers;
using System.Runtime.InteropServices;
using System.Security;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using Microsoft.Win32;
using static KVMPanel.Host.Core.Services.JsonCard;

namespace KVMPanel.Host.Core.Services;

/// <summary>What the host adds to the Basalt documents.</summary>
/// <param name="CanStart">A start command is configured.</param>
/// <param name="LoadS">How long the last finished load took as polled here, double.NaN when none was seen.</param>
/// <param name="NextModel">The model Start/Load brings up, null when unknown.</param>
public sealed record LocalLlmHost(bool CanStart, double LoadS, string? NextModel);

/// <summary>
/// Polls the local Basalt server (KVMPANEL_LLM_URL, default http://127.0.0.1:8080) once a second and keeps the
/// latest card for the Dashboard. Action() runs the panel's start and load requests off the caller's thread.
/// </summary>
public sealed partial class LocalLlm : IDisposable
{
    internal const int History = 60, Cells = 1024, MaxSlots = 4, MaxModels = 16, NameSize = 129;
    internal const int PollMs = 1000, HttpTimeoutMs = 800, BodyLimit = 512 * 1024, MinRead = 512, NameLimit = 128,
                     StartGuardMs = 30000, LoadTimeoutMs = 900000, AddressLimit = 512, CommandLimit = 2048;
    internal const string DefaultUrl = "http://127.0.0.1:8080";
    internal const string UrlEnv = "KVMPANEL_LLM_URL", RegistryPath = @"Software\KVMPanel\Telemetry",
                          StartValue = "BasaltStart", ModelValue = "BasaltModel";

    private readonly object _gate = new();
    private readonly ManualResetEvent _stop = new(false);
    private readonly AutoResetEvent _wake = new(false);
    private Thread? _worker;
    private JsonObject? _latest;
    private string _requested = "";
    private string[] _modelIds = [];
    private string _address = DefaultUrl;
    private string? _baseUrl;
    private int _loadRunning; /* one /v1/load at a time */
    private CancellationTokenSource _cancel = new(); /* cancelled by Stop: aborts the polls and a pending load */

    /// <summary>For tests: the Basalt address to use instead of KVMPANEL_LLM_URL or the default.</summary>
    internal string? AddressOverride { get; init; }

    /// <summary>
    /// Build the Dashboard card from Basalt's /health, /metrics and /slots documents.
    /// </summary>
    /// <param name="health">parsed /health, or null when the server did not answer</param>
    /// <param name="metrics">parsed /metrics, or null when unavailable</param>
    /// <param name="slots">parsed /slots (an array), or null when unavailable</param>
    /// <param name="host">start command, load time and next model from this side</param>
    public static JsonObject Build(JsonNode? health, JsonNode? metrics, JsonNode? slots, LocalLlmHost host)
    {
        var card = new JsonObject();
        var live = Member(metrics, "live");
        var requests = Member(metrics, "requests");
        string state = "offline";
        double? percent = null;
        if (health is not null)
        {
            if (IsTrue(Member(health, "loading")))
            {
                state = "loading";
                percent = Number(health, "percent");
            }
            else if (!IsTrue(Member(health, "loaded")))
            {
                state = "unloaded";
            }
            else if (ModelAsleep(metrics))
            {
                state = "asleep";
            }
            else
            {
                state = StateName(Text(Member(live, "state")));
            }
        }
        bool loaded = health is not null && state != "loading" && state != "unloaded" && state != "asleep";
        bool generating = loaded && state == "generating";
        bool reading = loaded && state == "reading";

        string model = Cut(Text(Member(health, "model")), NameLimit);
        double? liveDecode = generating ? Number(live, "tok_s") : null;
        double? livePrefill = reading ? Number(live, "prefill_tok_s_mean") : null;
        bool decodeLive = liveDecode is not null;
        bool prefillLive = livePrefill is { } mean && mean > 0;
        double? decode = !loaded ? null : decodeLive ? liveDecode : LastDecode(requests);
        double? prefill = !loaded ? null : prefillLive ? livePrefill : LastPrefill(requests);
        double? ttft = loaded ? Number(Item(requests, 0), "ttft_s") : null;
        var liveSlots = Member(live, "slots");
        double? context = null;
        if (generating || reading)
        {
            double? prompt = Number(live, "prompt_tokens"), generated = Number(live, "generated");
            context = prompt is { } promptTokens ? promptTokens + (generated ?? 0) : null;
        }
        double? contextMax = Number(Member(metrics, "engine"), "context");
        contextMax ??= Number(health, "max_context");

        card["state"] = state;
        card["model"] = model.Length > 0 ? JsonValue.Create(model) : null;
        AddRate(card, "load_percent", percent is { } p ? Math.Min(p, 100) : null);
        AddRate(card, "decode_tok_s", decode);
        card["decode_live"] = decodeLive;
        AddRate(card, "prefill_tok_s", prefill);
        card["prefill_live"] = prefillLive;
        AddRate(card, "ttft_s", ttft);
        AddCount(card, "slots_active", loaded ? Number(liveSlots, "active") : null);
        AddCount(card, "slots_total", loaded ? Number(liveSlots, "total") : null);
        AddCount(card, "queued", loaded ? Number(live, "queued") : null);
        AddCount(card, "context_tokens", context);
        AddCount(card, "context_max", loaded ? contextMax : null);
        card["can_start"] = host.CanStart;
        AddRate(card, "load_s", double.IsFinite(host.LoadS) ? host.LoadS : null);
        AddText(card, "next_model", host.NextModel, NameLimit);

        /* the newest request, for the expert split */
        var last = loaded ? Item(requests, 0) : null;
        var best = Member(Member(metrics, "best"), "decode");
        bool oneRunning = generating && Number(Member(live, "slots"), "active") == 1;
        AddHistory(card, "decode_history", loaded ? Member(Member(metrics, "history"), "tok_s") : null, History);
        AddText(card, "phase", oneRunning ? Text(Member(live, "phase")) : null, 32);
        AddRate(card, "best_decode_tok_s", loaded ? Number(best, "tok_s") : null);
        AddSlots(card, loaded ? slots : null, metrics);
        if (loaded)
            AddExperts(card, metrics, last);
        else
            card["experts"] = null;
        return card;
    }

    /// <summary>Keep Basalt's state names short and lowercase; anything odd becomes "idle".</summary>
    internal static string StateName(string? state)
    {
        int length = 0;
        while (state is not null && length < state.Length && length < 24 &&
               (state[length] is >= 'a' and <= 'z' || state[length] == '_'))
            ++length;
        if (length == 0 || (state is not null && length < state.Length))
            return "idle";
        return state![..length];
    }

    /// <summary>A model is asleep once no loaded model is awake, and one sleeping model is enough.</summary>
    internal static bool ModelAsleep(JsonNode? metrics)
    {
        if (Member(metrics, "models") is not JsonArray models)
            return false;
        foreach (var model in models)
        {
            if (Text(Member(Member(model, "status"), "value")) == "loaded" && !IsTrue(Member(model, "asleep")))
                return false;
        }
        foreach (var model in models)
        {
            if (IsTrue(Member(model, "asleep")))
                return true;
        }
        return false;
    }

    /// <summary>Rate of the newest request that read enough new prompt tokens, as Basalt's own page shows it.</summary>
    internal static double? LastPrefill(JsonNode? requests)
    {
        if (requests is not JsonArray list)
            return null;
        foreach (var request in list)
        {
            double? prompt = Number(request, "prompt_tokens"), ms = Number(request, "prompt_ms");
            double reused = Number(request, "reused") ?? 0;
            if (prompt is { } p && ms is { } m && m > 0 && p - reused >= MinRead)
                return (p - reused) / (m / 1000);
        }
        return null;
    }

    /// <summary>Decode rate of the newest request that has one.</summary>
    internal static double? LastDecode(JsonNode? requests)
    {
        if (requests is not JsonArray list)
            return null;
        foreach (var request in list)
        {
            double? rate = Number(request, "decode_tok_s");
            if (rate is not null)
                return rate;
        }
        return null;
    }

    /// <summary>Where the last request's expert lookups were served, and the sampled expert map as two digit strings.</summary>
    internal static void AddExperts(JsonObject card, JsonNode? metrics, JsonNode? last)
    {
        var engine = Member(metrics, "engine");
        var map = Member(metrics, "experts_map");
        double? held = Number(engine, "expert_slots"), total = Number(engine, "expert_total");
        if (total is not { } totalValue || totalValue <= 0)
        {
            card["experts"] = null;
            return;
        }
        bool spill = engine?["spill"] is JsonObject;
        bool resident = !spill && held is { } heldValue && heldValue >= totalValue;
        double? peer = Number(last, "pcie_share");
        double? hit = resident ? 1 : Number(last, "hit_rate");
        double? ssd = spill ? Number(last, "ssd_share") : 0;
        if (spill && ssd is null && hit is not null)
            ssd = 0;
        double other = peer ?? 0;

        var experts = new JsonObject();
        card["experts"] = experts;
        AddRate(experts, "vram", hit is { } hitValue ? Round(hitValue * (1 - other) * 1000) / 10 : null);
        AddRate(experts, "peer", peer is { } peerValue ? Round(peerValue * 1000) / 10 : null);
        AddRate(experts, "cpu",
            hit is { } hitRate ? Round(Math.Max(0, (1 - hitRate) * (1 - other) - (ssd ?? 0)) * 1000) / 10 : null);
        AddRate(experts, "ssd", spill && ssd is { } ssdValue ? Round(ssdValue * 1000) / 10 : null);
        AddCount(experts, "held", held);
        AddCount(experts, "total", total);

        /* cells[i] = tier (0 VRAM, 1 peer card, 2 CPU RAM, 3 SSD) plus 4 when looked up off the GPU in the last
           second; heat[i] = brightness 0-9 from recent lookups. */
        var tiers = map?["tier"] as JsonArray;
        var recent = map?["recent"] as JsonArray;
        var routed = map?["routed"] as JsonArray;
        int count = Math.Min(tiers?.Count ?? 0, Cells);
        var cells = new char[count];
        var heat = new char[count];
        for (int i = 0; i < count; ++i)
        {
            double? tier = Finite(Item(tiers, i));
            int tierIndex = tier is { } t && t >= 0 && t <= 3 ? (int)t : 2;
            double? hits = Finite(Item(routed, i));
            double? recentHits = Finite(Item(recent, i));
            double bright = 1 - Math.Exp(-(recentHits is { } v && v > 0 ? v : 0) / 8);
            cells[i] = (char)('0' + tierIndex +
                              (hits is { } lookups && lookups > 0 && tierIndex >= 2 ? 4 : 0));
            heat[i] = (char)('0' + (int)Round(bright * 9));
        }
        experts["cells"] = new string(cells);
        experts["heat"] = new string(heat);
    }

    /// <summary>A slot's newest request; one the server did not place in a slot ran in slot 0 (Basalt's own rule).</summary>
    internal static JsonNode? SlotLast(JsonNode? requests, double? id)
    {
        if (requests is not JsonArray list)
            return null;
        double slotId = id ?? 0;
        foreach (var request in list)
        {
            double? requestSlot = Finite(Member(request, "slot"));
            if (requestSlot is { } s ? s == slotId : slotId == 0)
                return request;
        }
        return null;
    }

    /// <summary>
    /// The first four slots: idle / reading / decoding, the decode rate (live while decoding, otherwise the
    /// slot's last request) and the context in use.
    /// </summary>
    internal static void AddSlots(JsonObject card, JsonNode? slotList, JsonNode? metrics)
    {
        var list = new JsonArray();
        card["slots"] = list;
        var requests = Member(metrics, "requests");
        if (slotList is not JsonArray slots)
            return;
        int index = 0;
        foreach (var slot in slots)
        {
            if (index == MaxSlots)
                break;
            double? id = Number(slot, "id");
            bool run = IsTrue(Member(slot, "is_processing"));
            string? slotState = Text(Member(slot, "state"));
            bool decoding = run && slotState != "prefill";
            double? live = decoding ? Number(slot, "tok_s") : null;
            double? entryId = id ?? index;
            var entry = new JsonObject();
            list.Add((JsonNode)entry);
            AddCount(entry, "id", entryId);
            entry["state"] = !run ? "idle" : decoding ? "decoding" : "reading";
            AddRate(entry, "tok_s", live ?? Number(SlotLast(requests, entryId), "decode_tok_s"));
            entry["tok_s_live"] = live is not null;
            AddCount(entry, "ctx_used", Number(slot, "ctx_used"));
            AddCount(entry, "n_ctx", Number(slot, "n_ctx"));
            ++index;
        }
    }

    /// <summary>Start polling. Returns false when the worker could not start.</summary>
    public bool Start()
    {
        lock (_gate)
        {
            if (_worker is not null)
                return true;
            _address = AddressOverride ??
                (Environment.GetEnvironmentVariable(UrlEnv) is { Length: > 0 and < AddressLimit } custom
                    ? custom
                    : DefaultUrl);
            _baseUrl = SplitBaseUrl(_address);
            _stop.Reset();
            _wake.Reset();
            _cancel = new CancellationTokenSource();
            try
            {
                var worker = new Thread(Poll) { IsBackground = true, Name = "KVMPanel.LocalLlm" };
                _worker = worker;
                worker.Start();
                return true;
            }
            catch (Exception e) when (e is InvalidOperationException or OutOfMemoryException)
            {
                _worker = null;
                return false;
            }
        }
    }

    /// <summary>Stop the polling worker and discard the latest card.</summary>
    public void Stop()
    {
        Thread? worker;
        CancellationTokenSource cancel;
        lock (_gate)
        {
            worker = _worker;
            _worker = null;
            cancel = _cancel;
        }
        if (worker is null)
            return;
        _stop.Set();
        cancel.Cancel();
        worker.Join();
        lock (_gate)
            _latest = null;
    }

    /// <summary>An owned copy of the latest card, or null before the first poll.</summary>
    public JsonObject? Snapshot()
    {
        lock (_gate)
            return _latest.Duplicate();
    }

    /// <summary>
    /// Run a Dashboard request once: "start" runs the saved BasaltStart command when Basalt is offline, "load"
    /// asks a running Basalt to load the default model (BasaltModel, else Basalt's own). Returns at once; the
    /// work runs off the caller's thread.
    /// </summary>
    public void Action(string action)
    {
        if (action != "start" && action != "load")
            return;
        lock (_gate)
        {
            _requested = action;
            _wake.Set();
        }
    }

    /// <summary>Model ids Basalt listed at the last poll (GET /v1/models).</summary>
    public string[] Models()
    {
        lock (_gate)
            return (string[])_modelIds.Clone();
    }

    public void Dispose() => Stop();

    /// <summary>The base URL without trailing slashes, or null when the configured address is not http(s).</summary>
    internal static string? SplitBaseUrl(string address)
    {
        if (!Uri.TryCreate(address, UriKind.Absolute, out var uri) ||
            (uri.Scheme != Uri.UriSchemeHttp && uri.Scheme != Uri.UriSchemeHttps))
            return null;
        return uri.GetLeftPart(UriPartial.Authority) + uri.AbsolutePath.TrimEnd('/');
    }

    /// <summary>
    /// A string value of the settings key with leading spaces removed; empty when it is absent, not a string or
    /// does not fit the buffer the C code used.
    /// </summary>
    internal static string Setting(string name, int bufferChars)
    {
        string value = "";
        try
        {
            using var key = Registry.CurrentUser.OpenSubKey(RegistryPath);
            if (key?.GetValue(name) is string text && text.Length < bufferChars)
                value = text;
        }
        catch (Exception e) when (e is SecurityException or UnauthorizedAccessException or ArgumentException)
        {
        }
        return value.TrimStart(' ');
    }

    /// <summary>
    /// The default model saved by the settings window (BasaltModel). Empty when none is saved, or when Basalt
    /// lists its models and this one is not among them: then Basalt picks its own.
    /// </summary>
    internal string DefaultModel()
    {
        string model = Setting(ModelValue, NameSize);
        if (model.Length == 0 || Encoding.UTF8.GetByteCount(model) > NameLimit)
            return "";
        bool listed, known;
        lock (_gate)
        {
            known = _modelIds.Length > 0;
            listed = Array.Exists(_modelIds, id => id == model);
        }
        return known && !listed ? "" : model;
    }

    /// <summary>Keep the ids from GET /v1/models; an unreachable Basalt keeps the last list.</summary>
    internal void RememberModels(JsonNode? models)
    {
        if (Member(models, "data") is not JsonArray data)
            return;
        var ids = new List<string>(MaxModels);
        foreach (var entry in data)
        {
            string? id = Text(Member(entry, "id"));
            if (!string.IsNullOrEmpty(id) && ids.Count < MaxModels)
                ids.Add(Cut(id, NameLimit));
        }
        lock (_gate)
            _modelIds = [.. ids];
    }

    private void Publish(JsonObject card)
    {
        lock (_gate)
            _latest = card;
    }

    private void Poll()
    {
        using var client = NewClient(HttpTimeoutMs);
        CancellationToken ct;
        lock (_gate)
            ct = _cancel.Token;
        string baseUrl = _baseUrl ?? "";
        var healthUrl = baseUrl + "/health";
        var metricsUrl = baseUrl + "/metrics";
        var slotsUrl = baseUrl + "/slots";
        var modelsUrl = baseUrl + "/v1/models";
        bool usable = _baseUrl is not null;
        long lastStart = 0, loadingSince = 0, pendingUntil = 0;
        double? loadS = null;
        string pendingModel = "";
        do
        {
            var health = usable ? GetJson(client, healthUrl, ct) : null;
            var metrics = IsTrue(Member(health, "loaded")) ? GetJson(client, metricsUrl, ct) : null;
            var slots = metrics is not null ? GetJson(client, slotsUrl, ct) : null;
            var models = health is not null ? GetJson(client, modelsUrl, ct) : null;
            RememberModels(models);

            /* time a load from the first poll that sees it to the first that sees the model up; 1 s resolution */
            long now = Environment.TickCount64;
            if (IsTrue(Member(health, "loading")))
            {
                if (loadingSince == 0)
                {
                    loadingSince = now;
                    loadS = null;
                }
            }
            else
            {
                if (loadingSince != 0 && IsTrue(Member(health, "loaded")))
                    loadS = (now - loadingSince) / 1000.0;
                loadingSince = 0;
            }

            string next = DefaultModel();
            var host = new LocalLlmHost(Setting(StartValue, CommandLimit).Length > 0, loadS ?? double.NaN,
                                        next.Length > 0 ? next : Text(Member(health, "model")));
            var card = Build(health, metrics, slots, host);
            RunRequest(Text(Member(card, "state")) ?? "", ref lastStart, ref pendingModel, ref pendingUntil, ct);
            FollowStart(ref pendingModel, ref pendingUntil, health, ct);
            Publish(card);
        }
        while (WaitHandle.WaitAny([_stop, _wake], PollMs) != 0);
    }

    /// <summary>Act on a queued request, but only in the state it was meant for.</summary>
    private void RunRequest(string state, ref long lastStart, ref string pendingModel, ref long pendingUntil,
                            CancellationToken ct)
    {
        string action;
        lock (_gate)
        {
            action = _requested;
            _requested = "";
        }
        long now = Environment.TickCount64;
        if (action == "start" && state == "offline" && (lastStart == 0 || now - lastStart >= StartGuardMs))
        {
            lastStart = now;
            pendingModel = DefaultModel();
            pendingUntil = now + LoadTimeoutMs;
            LaunchStart();
        }
        else if (action == "load" && state == "unloaded")
        {
            StartLoad(DefaultModel(), ct);
        }
    }

    /// <summary>
    /// Basalt loads its first configured model at start. When the default is another one, ask for it once Basalt
    /// has settled: after its own load, or at once if it started without loading anything.
    /// </summary>
    private void FollowStart(ref string pendingModel, ref long pendingUntil, JsonNode? health, CancellationToken ct)
    {
        if (pendingModel.Length == 0)
            return;
        string? shown = Text(Member(health, "model"));
        bool same = shown is not null && shown == pendingModel;
        if (Environment.TickCount64 >= pendingUntil ||
            (health is not null && same && !IsFalse(Member(health, "loaded"))))
        {
            pendingModel = "";
        }
        else if (health is not null && !IsTrue(Member(health, "loading")))
        {
            StartLoad(pendingModel, ct);
            pendingModel = "";
        }
    }

    /// <summary>Load model (Basalt's own choice when empty), one load at a time.</summary>
    private void StartLoad(string model, CancellationToken ct)
    {
        if (_baseUrl is null || Interlocked.CompareExchange(ref _loadRunning, 1, 0) != 0)
            return;
        var body = new JsonObject();
        if (model.Length > 0)
            body["model"] = model;
        var payload = Encoding.UTF8.GetBytes(body.ToJsonString());
        var url = _baseUrl + "/v1/load";
        try
        {
            var thread = new Thread(() =>
            {
                try
                {
                    PostLoad(url, payload, ct);
                }
                finally
                {
                    Interlocked.Exchange(ref _loadRunning, 0);
                }
            })
            { IsBackground = true, Name = "KVMPanel.LocalLmLoad" };
            thread.Start();
        }
        catch (Exception e) when (e is InvalidOperationException or OutOfMemoryException)
        {
            Interlocked.Exchange(ref _loadRunning, 0);
        }
    }

    /// <summary>POST /v1/load and drop the reply; loading can take minutes, so this thread gets the long timeout.</summary>
    private static void PostLoad(string url, byte[] payload, CancellationToken ct)
    {
        try
        {
            using var client = NewClient(LoadTimeoutMs);
            using var content = new ByteArrayContent(payload);
            content.Headers.ContentType = new MediaTypeHeaderValue("application/json");
            using var response = client.PostAsync(url, content, ct).GetAwaiter().GetResult();
            if (response.StatusCode == HttpStatusCode.OK)
                _ = ReadJson(response.Content.ReadAsStream());
        }
        catch (Exception e) when (e is HttpRequestException or TaskCanceledException or IOException
                                    or JsonException or NotSupportedException or UriFormatException)
        {
        }
    }

    /// <summary>Launch the configured start command detached and without a console window.</summary>
    private void LaunchStart()
    {
        string command = Setting(StartValue, CommandLimit);
        if (command.Length == 0)
            return;
        var startup = new Native.STARTUPINFOW
        {
            cb = Marshal.SizeOf<Native.STARTUPINFOW>(),
        };
        if (Native.CreateProcessW(null, command, IntPtr.Zero, IntPtr.Zero, false,
                Native.CreateNoWindow | Native.CreateNewProcessGroup, IntPtr.Zero, null, ref startup,
                out var process))
        {
            Native.CloseHandle(process.hThread);
            Native.CloseHandle(process.hProcess);
        }
    }

    /// <summary>
    /// A session that talks to no proxy, as WinHTTP's NO_PROXY session did. Replies are read whole within the
    /// timeout (a server that stalls mid-body times out too) and capped at the body limit.
    /// </summary>
    private static HttpClient NewClient(int timeoutMs) =>
        new(new HttpClientHandler { UseProxy = false })
        {
            Timeout = TimeSpan.FromMilliseconds(timeoutMs),
            MaxResponseContentBufferSize = BodyLimit,
        };

    /// <summary>Send one GET and parse the JSON reply; null on any failure, as C's request() was.</summary>
    internal static JsonNode? GetJson(HttpClient client, string url, CancellationToken ct = default)
    {
        try
        {
            using var response = client.GetAsync(url, ct).GetAwaiter().GetResult();
            if (response.StatusCode != HttpStatusCode.OK)
                return null;
            return ReadJson(response.Content.ReadAsStream());
        }
        catch (Exception e) when (e is HttpRequestException or TaskCanceledException or IOException
                                    or JsonException or NotSupportedException or UriFormatException)
        {
            return null;
        }
    }

    /// <summary>The body as one JSON document; null when it is empty, fills the buffer or is not complete JSON.</summary>
    internal static JsonNode? ReadJson(Stream stream)
    {
        var buffer = new byte[BodyLimit];
        int total = 0;
        while (total < BodyLimit)
        {
            int got = stream.Read(buffer, total, BodyLimit - total);
            if (got == 0)
                break;
            total += got;
        }
        return total is 0 or BodyLimit ? null : JsonNode.Parse(buffer.AsSpan(0, total));
    }

    /// <summary>The few kernel32 calls C's launch_start() used; a raw command line, no console, new process group.</summary>
    private static partial class Native
    {
        internal const uint CreateNoWindow = 0x0800_0000, CreateNewProcessGroup = 0x0000_0200;

        [StructLayout(LayoutKind.Sequential)]
        internal struct STARTUPINFOW
        {
            internal int cb;
            internal IntPtr lpReserved, lpDesktop, lpTitle;
            internal int dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags;
            internal short wShowWindow, cbReserved2;
            internal IntPtr lpReserved2, hStdInput, hStdOutput, hStdError;
        }

        [StructLayout(LayoutKind.Sequential)]
        internal struct PROCESS_INFORMATION
        {
            internal IntPtr hProcess, hThread;
            internal int dwProcessId, dwThreadId;
        }

        [LibraryImport("kernel32.dll", SetLastError = true, StringMarshalling = StringMarshalling.Utf16)]
        [return: MarshalAs(UnmanagedType.Bool)]
        internal static partial bool CreateProcessW(
            string? lpApplicationName, string lpCommandLine, IntPtr lpProcessAttributes, IntPtr lpThreadAttributes,
            [MarshalAs(UnmanagedType.Bool)] bool bInheritHandles, uint dwCreationFlags, IntPtr lpEnvironment,
            string? lpCurrentDirectory, ref STARTUPINFOW lpStartupInfo, out PROCESS_INFORMATION lpProcessInformation);

        [LibraryImport("kernel32.dll", SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        internal static partial bool CloseHandle(IntPtr handle);
    }
}
