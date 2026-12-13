// Port of transmit_worker and disconnect_usb in pc-telemetry main.c, the HID side of usb_update_ui.c,
// and the queueing of companion_ui.c: one transmit thread owns the HID handle.

using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using KVMPanel.Host.Contracts;
using KVMPanel.Host.Core.Telemetry;

namespace KVMPanel.Host.Core.Usb;

/// <summary>Implemented by the host shell.</summary>
public interface IHostContext
{
    /// <summary>Current values and generation (bumped on every settings change).</summary>
    HostLinkSettings Settings { get; }
    /// <summary>Set by the sampling thread after each sample; must be an auto-reset event.</summary>
    WaitHandle SampleReady { get; }
    /// <summary>Copies the latest sample of this generation into target when it is newer than lastSent; returns its number or 0.</summary>
    ulong TryCopyLatest(Sample target, uint generation, ulong lastSent);
    /// <summary>HostBclk.None when BCLK control is off.</summary>
    HostBclk Bclk();
    /// <summary>ai_quota_snapshot().</summary>
    JsonNode? Quota();
    JsonNode? Applications();
    JsonNode? Media();
    /// <summary>local_llm_snapshot().</summary>
    JsonNode? Llm();
    /// <summary>The companion "hardware" object: short names of the PC's parts.</summary>
    JsonNode? Hardware();
    void MediaAction(string action);
    void LlmAction(string action);
}

public sealed record HostLinkSettings(int IntervalMs, bool AllowClipboard, uint Generation);

/// <summary>What the service uses from Windows; tests substitute simulated devices.</summary>
internal sealed class UsbDependencies
{
    public Func<IHidDevice?> Open { get; init; } = HidDevice.Open;
    public Func<long> Now { get; init; } = () => Environment.TickCount64;
    public IAgentSources Agent { get; init; } = new WindowsAgentSources();
    public Func<bool> ActiveInstanceExists { get; init; } = SessionMarker.ActiveInstanceExists;
    public IBulkPort Bulk { get; init; } = new WinUsbPort();
}

public sealed class UsbService : IDisposable
{
    private static readonly UpdateProgress Idle = new(false, "idle", 0, "", null, false, false);
    private static readonly string[] StageNames = ["digest", "authorize", "connect", "upload", "verify", "install", "restore"];
    private static readonly string[] StageLabels =
    [
        "Computing package SHA-256", "Requesting update mode over HID",
        "Waiting for the WinUSB update interface", "Sending the package over USB 2.0 High-Speed bulk",
        "Board is verifying the package", "Board is installing the package", "Waiting for normal USB to return",
    ];

    private readonly IHostContext context;
    private readonly UsbDependencies dependencies;
    private readonly HostAgent agent;
    private readonly BoardSession board;
    private readonly CompanionCards cards;
    private readonly ManualResetEvent cancel = new(false); // usb_cancel
    private readonly AutoResetEvent ready = new(false);    // usb_ready
    private readonly object gate = new();
    private readonly object updateGate = new();
    private Thread? worker;
    private volatile bool stopping, connected, peer;
    private bool wakePending;
    private UpdateJob? job, pendingUpdate;
    private UpdateProgress update = Idle;

    public UsbService(IHostContext context) : this(context, new UsbDependencies()) { }

    internal UsbService(IHostContext context, UsbDependencies dependencies)
    {
        this.context = context;
        this.dependencies = dependencies;
        agent = new HostAgent(dependencies.Agent);
        board = new BoardSession(dependencies.Now);
        board.Reconnected += result => BoardReconnected?.Invoke(result);
        cards = new CompanionCards(context, dependencies.Now, () => board.Pending);
    }

    public bool Connected => connected;
    /// <summary>companion_ui_peer().</summary>
    public bool Peer => peer;
    public BoardStatus Board => board.Status;
    public event Action<JsonObject>? BoardReconnected;

    public UpdateProgress Update
    {
        get
        {
            lock (updateGate)
                return update;
        }
    }

    public event Action<UpdateProgress>? UpdateChanged;

    /// <summary>Start the transmit thread (transmit_worker).</summary>
    public void Start()
    {
        if (worker != null)
            return;
        stopping = false;
        worker = new Thread(TransmitWorker) { IsBackground = true, Name = "KVMPanel USB" };
        worker.Start();
    }

    /// <summary>Cancel and join the transmit thread and a running update.</summary>
    public void Stop()
    {
        stopping = true;
        cancel.Set();
        ready.Set();
        Thread? updater;
        lock (updateGate)
        {
            job?.Cancel.Set();
            updater = job?.Thread;
        }
        worker?.Join();
        worker = null;
        updater?.Join();
        board.FailAll("usb_disconnected");
        connected = peer = false;
    }

    /// <summary>Settings changed: interrupt the current transfer and apply the new generation.</summary>
    public void Wake()
    {
        lock (gate)
        {
            wakePending = true;
            cancel.Set();
        }
        ready.Set();
    }

    /// <summary>Board JSON-RPC through HID (config.get, config.patch, usb.apply); the board trusts its USB host.
    /// Returns the board's reply object, or {"error":"usb_disconnected"|"usb_timeout"|...}.
    /// The parameters must not change until the task completes.</summary>
    public Task<JsonObject> BoardCallAsync(string method, JsonObject? parameters, CancellationToken ct)
    {
        var request = new BoardRequest(BoardSession.OperationOf(method), method, parameters);
        if (stopping)
            return Task.FromResult(BoardSession.ErrorReply("usb_disconnected"));
        board.Enqueue(request);
        ready.Set();
        if (ct.CanBeCanceled)
        {
            var registration = ct.Register(() =>
            {
                if (board.Withdraw(request))
                    request.Completion.TrySetCanceled(ct);
            });
            request.Completion.Task.ContinueWith(_ => registration.Dispose(), TaskScheduler.Default);
        }
        return request.Completion.Task;
    }

    private void Disconnect(ref UsbLink? link)
    {
        link?.Dispose();
        link = null;
        board.Detach();
        cards.Detach();
    }

    /// <summary>Deliver the latest complete sample and coalesce queued samples if the USB link is slower.</summary>
    private void TransmitWorker()
    {
        var sample = new Sample();
        UsbLink? link = null;
        long nextUsb = 0, nextLabels = 0;
        ulong session = (ulong)Environment.TickCount64 ^ ((ulong)(uint)Environment.ProcessId << 32);
        ulong sent = 0;
        uint generation = 0;
        var now = dependencies.Now;
        while (!stopping)
        {
            HostLinkSettings settings;
            lock (gate)
            {
                settings = context.Settings;
                if ((settings.Generation != generation || wakePending) && !stopping)
                    cancel.Reset();
                wakePending = false;
            }
            long time = now();
            if (settings.Generation != generation)
            {
                generation = settings.Generation;
                ++session;
                nextLabels = time;
                sent = 0;
            }
            if (dependencies.ActiveInstanceExists())
            {
                Disconnect(ref link);
                connected = peer = false;
                board.Service(null, cancel);
                WaitHandle.WaitAny([ready, context.SampleReady], 250);
                continue;
            }
            if (time >= nextUsb && link == null)
            {
                var device = dependencies.Open();
                nextUsb = time + 2500;
                if (device != null)
                {
                    link = new UsbLink(device, agent, now, () => board.Pending);
                    ++session;
                    nextLabels = time;
                    sent = 0;
                }
            }
            var bclk = context.Bclk();
            if (link != null)
            {
                var host = new AgentSettings(settings.AllowClipboard, bclk);
                var result = link.ServiceAgent(host, cancel);
                if (result == UsbResult.Lost)
                    Disconnect(ref link);
                else if (result == UsbResult.Interrupted)
                    continue;
            }
            if (UpdateService(link) == UsbResult.Lost)
                Disconnect(ref link);
            if (board.Service(link, cancel) == UsbResult.Lost)
                Disconnect(ref link);
            long sendNow = now();
            if (link != null)
            {
                link.Configure(session, (uint)settings.IntervalMs, settings.AllowClipboard, bclk.State != null);
                var announcements = link.Announce(cancel);
                if (announcements == UsbResult.Lost)
                    Disconnect(ref link);
                else if (announcements == UsbResult.Interrupted)
                    continue;
            }
            if (link != null && board.Peer && cards.Tick(link, cancel) == UsbResult.Lost)
                Disconnect(ref link);
            if (link != null)
            {
                ulong captured = context.TryCopyLatest(sample, generation, sent);
                bool labels = sendNow >= nextLabels;
                if (captured != 0)
                {
                    var result = link.Send(sample, labels, cancel);
                    if (result == UsbResult.Lost)
                        Disconnect(ref link);
                    sent = captured;
                    if (labels && result == UsbResult.Ok)
                        nextLabels = sendNow + 30000;
                    if (result == UsbResult.Interrupted)
                        continue;
                }
            }
            connected = link != null;
            peer = board.Peer;
            long announcement = link != null ? link.AnnouncementDeadline : nextUsb;
            long cardsDeadline = link != null && board.Peer ? cards.Deadline : long.MaxValue;
            long deadline = Math.Min(Math.Min(announcement, board.Deadline), cardsDeadline);
            long after = now();
            var input = link?.Input;
            WaitHandle[] signals = input != null ? [ready, context.SampleReady, input] : [ready, context.SampleReady];
            WaitHandle.WaitAny(signals, after < deadline ? (int)Math.Min(deadline - after, int.MaxValue) : 0);
        }
        link?.Dispose();
        connected = peer = false;
    }

    // ---- USB update (usb_update_ui.c without the window) ----

    private sealed class UpdateJob(string path) : IDisposable
    {
        public string Path { get; } = path;
        public ManualResetEvent Cancel { get; } = new(false);
        public ManualResetEvent AuthorizationDone { get; } = new(false);
        public UpdateAccess? Authorization { get; set; }
        public UpdateResult Result { get; } = new();
        public Thread? Thread { get; set; }
        public int Percent { get; set; }

        public void Dispose()
        {
            Cancel.Dispose();
            AuthorizationDone.Dispose();
        }
    }

    private void SetUpdate(UpdateProgress progress)
    {
        lock (updateGate)
            update = progress;
        UpdateChanged?.Invoke(progress);
    }

    /// <summary>Start a USB update; throws InvalidOperationException while one is running.</summary>
    public void StartUpdate(string path)
    {
        lock (updateGate)
        {
            if (job != null)
                throw new InvalidOperationException("busy");
        }
        if (UsbUpdate.Package(path) == UpdatePackage.Unknown)
        {
            SetUpdate(Idle with { Stage = "failed", Message = "Choose an app package (.tar) or a system package (.kvs)." });
            return;
        }
        var running = new UpdateJob(path);
        running.Thread = new Thread(() => UpdateWorker(running)) { IsBackground = true, Name = "KVMPanel USB update" };
        lock (updateGate)
        {
            if (job != null)
            {
                running.Dispose();
                throw new InvalidOperationException("busy");
            }
            job = running;
        }
        SetUpdate(new UpdateProgress(true, "digest", 0, "Reading the package…", null, false, false));
        running.Thread.Start();
    }

    public void CancelUpdate()
    {
        lock (updateGate)
        {
            if (job == null)
                return;
            job.Cancel.Set();
        }
        var current = Update;
        SetUpdate(current with { Message = "Stopping the USB transfer…" });
    }

    private void UpdateWorker(UpdateJob running)
    {
        bool ok = UsbUpdate.UpdateFile(running.Path, running.Cancel, (access, result) => Authorize(running, access, result),
                                       (stage, percent) => Progress(running, stage, percent), () => stopping,
                                       dependencies.Bulk, running.Result);
        Done(running, ok);
    }

    private void Progress(UpdateJob running, UpdateStage stage, int percent)
    {
        var label = StageLabels[(int)stage];
        var text = stage is UpdateStage.Digest or UpdateStage.Upload ? $"{label} · {percent}%" : $"{label}…";
        if (stage != UpdateStage.Restore)
            running.Percent = percent;
        var current = Update;
        bool show = stage == UpdateStage.Restore || !running.Cancel.WaitOne(0);
        SetUpdate(new UpdateProgress(true, StageNames[(int)stage], running.Percent, show ? text : current.Message,
                                     null, running.Result.Uncertain, false));
    }

    /// <summary>Report transfer/install status separately from restoration of the normal USB profile.</summary>
    private void Done(UpdateJob running, bool ok)
    {
        var result = running.Result;
        var headline = result.Message;
        if (ok)
        {
            running.Percent = 100;
            headline = UsbUpdate.Package(running.Path) == UpdatePackage.System
                ? "System update written to the spare slot. Restart KVMPanel to switch to it."
                : "App update done. The board confirmed the new version started.";
        }
        var usbState = result.RestorePending ? "\r\nNormal USB has not reconnected yet. Wait for the board before going on."
            : ok ? "\r\nKVMPanel is back in normal USB mode." : "";
        var text = headline + (result.Uncertain ? "\r\nThe board may still be verifying or installing. Check the result before retrying." : "") + usbState +
                   (ok && result.Stc.Length > 0 ? "\r\n" + result.Stc : "");
        var stage = ok ? "done" : running.Cancel.WaitOne(0) ? "cancelled" : "failed";
        lock (updateGate)
            job = null;
        SetUpdate(new UpdateProgress(false, stage, running.Percent, text, result.Stc.Length > 0 ? result.Stc : null,
                                     result.Uncertain, result.RestorePending));
        running.Dispose();
    }

    /// <summary>Withdraw a queued request on cancel, or wait for the transmit thread to release an active one.</summary>
    private bool Authorize(UpdateJob running, UpdateAccess access, UpdateResult result)
    {
        running.Authorization = access;
        lock (updateGate)
            pendingUpdate = running;
        ready.Set();
        int status = WaitHandle.WaitAny([running.AuthorizationDone, running.Cancel], 12000);
        if (status != 0)
        {
            bool withdrawn;
            lock (updateGate)
            {
                withdrawn = pendingUpdate == running;
                if (withdrawn)
                    pendingUpdate = null;
            }
            if (withdrawn)
                result.Message = status == 1 ? "USB update cancelled."
                    : "No KVMPanel with HID management connected. Check the Download/COMM cable and the board's USB settings.";
            else
                running.AuthorizationDone.WaitOne();
        }
        return access.HasTicket;
    }

    /// <summary>usb_update_ui_service: the transmit thread is the sole owner of the management interface.</summary>
    private UsbResult UpdateService(UsbLink? link)
    {
        if (link?.Input == null)
            return UsbResult.Ok;
        UpdateJob? request;
        lock (updateGate)
        {
            request = pendingUpdate;
            pendingUpdate = null;
        }
        if (request == null)
            return UsbResult.Ok;
        var access = request.Authorization!;
        var status = UsbResult.Ok;
        if (request.Cancel.WaitOne(0))
        {
            request.Result.Message = "USB update cancelled.";
        }
        else if (dependencies.Bulk.Location(link.Parent) is not { } location)
        {
            request.Result.Message = "Cannot identify the USB port of this KVMPanel, so it cannot switch to update mode.";
        }
        else
        {
            access.Location = location;
            status = UpdateEnroll.Enroll(
                (byte[] message, out JsonNode? answer, WaitHandle c) =>
                    BoardSession.Exchange(link, message, out answer, c, HostAgent.TransferMs),
                request.Cancel, access, request.Result);
            if (access.MaySwitch)
                status = UsbResult.Lost;
        }
        request.AuthorizationDone.Set();
        return status;
    }

    public void Dispose()
    {
        Stop();
        cancel.Dispose();
        ready.Dispose();
    }
}
