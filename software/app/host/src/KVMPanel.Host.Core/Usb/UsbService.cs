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
    void MediaAction(string action);
    void LlmAction(string action);
}

public sealed record HostLinkSettings(int IntervalMs, bool AllowClipboard, string CaptureMonitor, uint Generation);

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
        "正在计算升级包 SHA-256", "正在通过 HID 登录并申请升级模式",
        "等待 WinUSB 升级接口", "正在通过 USB 2.0 High-Speed Bulk 发送升级包",
        "板端正在校验升级包", "板端正在安装升级包", "等待恢复普通 USB 功能",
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

    /// <summary>Board JSON-RPC through HID (auth.login, auth.password, config.get, config.patch, usb.apply).
    /// The token stays inside; login/password follow-ups (authorized config.get) as in run_operation.
    /// Returns the board's reply object, or {"error":"usb_disconnected"|"auth_required"|"usb_timeout"|...}.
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

    public void BoardLogout() => board.Logout();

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
                var host = new AgentSettings(settings.AllowClipboard, settings.CaptureMonitor, bclk);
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

    private sealed class UpdateJob(string path, string username, byte[] password) : IDisposable
    {
        public string Path { get; } = path;
        public string Username { get; } = username;
        public byte[] Password { get; } = password;
        public ManualResetEvent Cancel { get; } = new(false);
        public ManualResetEvent AuthorizationDone { get; } = new(false);
        public UpdateAccess? Authorization { get; set; }
        public UpdateResult Result { get; } = new();
        public Thread? Thread { get; set; }
        public int Percent { get; set; }

        public void Dispose()
        {
            CryptographicOperations.ZeroMemory(Password);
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

    /// <summary>Start a USB update; throws InvalidOperationException while one is running.
    /// The password is converted once and its buffer cleared after use.</summary>
    public void StartUpdate(string path, string username, string password)
    {
        lock (updateGate)
        {
            if (job != null)
                throw new InvalidOperationException("busy");
        }
        if (UsbUpdate.Package(path) == UpdatePackage.Unknown)
        {
            SetUpdate(Idle with { Stage = "failed", Message = "请选择应用升级包（.tar）或系统升级包（.kvs）。" });
            return;
        }
        var strict = new UTF8Encoding(false, true);
        byte[]? secret = null;
        bool valid = username.Length > 0 && username.Length <= UsbUpdate.UserChars &&
                     password.Length > 0 && password.Length <= UsbUpdate.PasswordChars;
        if (valid)
        {
            try
            {
                strict.GetByteCount(username);
                secret = strict.GetBytes(password);
            }
            catch (ArgumentException)
            {
                valid = false;
            }
        }
        if (!valid || secret == null)
        {
            SetUpdate(Idle with { Stage = "failed", Message = "请输入 KVMPanel 账号和密码。" });
            return;
        }
        var running = new UpdateJob(path, username, secret);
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
        SetUpdate(new UpdateProgress(true, "digest", 0, "正在读取升级包…", null, false, false));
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
        SetUpdate(current with { Message = "正在停止 USB 传输…" });
    }

    private void UpdateWorker(UpdateJob running)
    {
        bool ok = UsbUpdate.UpdateFile(running.Path, running.Cancel, (access, result) => Authorize(running, access, result),
                                       (stage, percent) => Progress(running, stage, percent), () => stopping,
                                       dependencies.Bulk, running.Result);
        CryptographicOperations.ZeroMemory(running.Password);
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
                ? "系统升级已写入备用槽。重启 KVMPanel 后切换系统。"
                : "应用升级完成，板端已确认新版本启动。";
        }
        var usbState = result.RestorePending ? "\r\n普通 USB 功能尚未重连，等待板端恢复后再操作。"
            : ok ? "\r\nKVMPanel 已恢复普通 USB 模式。" : "";
        var text = headline + (result.Uncertain ? "\r\n板端可能仍在校验或安装。确认结果后再重试。" : "") + usbState +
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
                result.Message = status == 1 ? "已取消 USB 升级。"
                    : "未连接到支持 HID 管理的 KVMPanel。请核对 Download/COMM 连接和板端 USB 设置。";
            else
                running.AuthorizationDone.WaitOne();
        }
        CryptographicOperations.ZeroMemory(running.Password);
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
            request.Result.Message = "已取消 USB 升级。";
        }
        else if (dependencies.Bulk.Location(link.Parent) is not { } location)
        {
            request.Result.Message = "无法确认 KVMPanel 所在的 USB 接口，当前连接无法切换升级模式。";
        }
        else
        {
            access.Location = location;
            status = UpdateEnroll.Enroll(
                (byte[] message, out JsonNode? answer, WaitHandle c) =>
                    BoardSession.Exchange(link, message, out answer, c, HostAgent.TransferMs),
                request.Username, request.Password, request.Cancel, access, request.Result);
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
