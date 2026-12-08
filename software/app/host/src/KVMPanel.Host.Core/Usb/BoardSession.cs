// Port of the transport part of pc-telemetry companion_ui.c: board JSON-RPC over HID, the login token,
// the usb.apply reconnect check and the ping that detects a companion-capable board.

using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using KVMPanel.Host.Contracts;

namespace KVMPanel.Host.Core.Usb;

internal enum BoardOperation { None, Login, Password, Get, Save, Apply, Verify }

/// <summary>One queued board call, completed on the transmit thread.</summary>
internal sealed class BoardRequest(BoardOperation operation, string method, JsonObject? parameters)
{
    public BoardOperation Operation { get; } = operation;
    public string Method { get; } = method;
    public JsonObject? Parameters { get; } = parameters;
    public TaskCompletionSource<JsonObject> Completion { get; } =
        new(TaskCreationOptions.RunContinuationsAsynchronously);
}

internal sealed class BoardSession(Func<long> now)
{
    private const int TokenSize = 128;

    private readonly object gate = new();
    private readonly Queue<BoardRequest> requests = new();
    private readonly byte[] token = new byte[TokenSize];
    private int tokenLength;
    // These fields belong to the transmit thread.
    private bool peer;
    private long nextPing, verifyAt, verifyUntil;
    private volatile bool needsPassword, loggedIn, verifying;
    private int reconnected;

    /// <summary>A board reply after usb.apply: the verify loop's config.get result or usb_reconnect_timeout.</summary>
    public event Action<JsonObject>? Reconnected;

    public BoardStatus Status => new(loggedIn, needsPassword, verifying, Volatile.Read(ref reconnected));

    public static BoardOperation OperationOf(string method) => method switch
    {
        "auth.login" => BoardOperation.Login,
        "auth.password" => BoardOperation.Password,
        "config.get" => BoardOperation.Get,
        "config.patch" => BoardOperation.Save,
        "usb.apply" => BoardOperation.Apply,
        _ => BoardOperation.None,
    };

    public static JsonObject ErrorReply(string error) => new() { ["error"] = error };

    private static bool Successful(JsonNode? response) => CJson.IsTrue(response, "ok");

    public void Enqueue(BoardRequest request)
    {
        lock (gate)
            requests.Enqueue(request);
    }

    /// <summary>Withdraw a request that has not started.</summary>
    public bool Withdraw(BoardRequest request)
    {
        lock (gate)
        {
            if (!requests.Contains(request))
                return false;
            var kept = requests.Where(r => r != request).ToList();
            requests.Clear();
            foreach (var r in kept)
                requests.Enqueue(r);
            return true;
        }
    }

    /// <summary>companion_ui_pending.</summary>
    public bool Pending
    {
        get
        {
            lock (gate)
                return requests.Count > 0;
        }
    }

    public void Logout()
    {
        lock (gate)
        {
            CryptographicOperations.ZeroMemory(token);
            tokenLength = 0;
            loggedIn = needsPassword = false;
        }
    }

    /// <summary>Fail every queued request, as when the worker stops.</summary>
    public void FailAll(string error)
    {
        List<BoardRequest> pending;
        lock (gate)
        {
            pending = [.. requests];
            requests.Clear();
        }
        foreach (var request in pending)
            Complete(request, ErrorReply(error));
    }

    /// <summary>Serialize the request as the C settings window built it, with the token added last.</summary>
    private byte[] Encode(string method, JsonObject? parameters, bool withToken)
    {
        using var writer = new CJsonWriter();
        writer.Raw((byte)'{');
        bool first = true;
        void Key(string key)
        {
            if (!first)
                writer.Raw((byte)',');
            first = false;
            writer.String(key);
            writer.Raw((byte)':');
        }
        void Method()
        {
            Key("method");
            writer.String(method);
        }
        // config.patch carried "patch" before "method"; every other call started with "method".
        if (method != "config.patch")
            Method();
        if (parameters != null)
        {
            foreach (var (key, value) in parameters)
            {
                if (key is "method" or "token")
                    continue;
                Key(key);
                CJson.Write(writer, value);
            }
        }
        if (method == "config.patch")
            Method();
        if (withToken)
        {
            Key("token");
            lock (gate)
                writer.String(token.AsSpan(0, tokenLength));
        }
        writer.Raw((byte)'}');
        return writer.ToArray();
    }

    /// <summary>exchange(): one RPC; the request and raw reply buffers are cleared.</summary>
    internal static UsbResult Exchange(UsbLink link, byte[] request, out JsonNode? response, WaitHandle cancel, int timeout)
    {
        var raw = new byte[UsbLink.ReplyLimit + 1];
        try
        {
            var result = link.CompanionRpc(request, raw, out var length, cancel, timeout);
            response = result == UsbResult.Ok ? CJson.Parse(raw.AsSpan(0, length)) : null;
            return result;
        }
        finally
        {
            CryptographicOperations.ZeroMemory(request);
            CryptographicOperations.ZeroMemory(raw);
        }
    }

    private UsbResult AuthorizedGet(UsbLink link, out JsonNode? result, WaitHandle cancel) =>
        Exchange(link, Encode("config.get", null, true), out result, cancel, HostAgent.TransferMs);

    private void Complete(BoardRequest? request, JsonObject result)
    {
        bool success = Successful(result);
        var operation = request?.Operation ?? BoardOperation.Verify;
        if (success)
        {
            needsPassword = false;
            if (operation == BoardOperation.Verify)
            {
                verifying = false;
                Interlocked.Increment(ref reconnected);
            }
        }
        else
        {
            var error = CJson.StringItem(result, "error");
            if (error == "password_change_required")
            {
                needsPassword = true;
            }
            else
            {
                needsPassword = false;
                // The board no longer accepts the token: show the login again.
                if (error is "unauthenticated" or "unauthorized" or "auth_required" or "session_expired")
                    Logout();
            }
            if (operation == BoardOperation.Verify)
                verifying = false;
        }
        lock (gate)
            loggedIn = tokenLength > 0 && !needsPassword;
        if (request != null)
            request.Completion.TrySetResult(result);
        else
            Reconnected?.Invoke(result);
    }

    private static JsonObject AsObject(JsonNode? node, string fallback) =>
        node as JsonObject ?? ErrorReply(fallback);

    private UsbResult RunOperation(UsbLink? link, BoardRequest job, WaitHandle cancel)
    {
        JsonNode? result = null;
        var status = UsbResult.Ok;
        bool haveToken;
        lock (gate)
            haveToken = tokenLength > 0;
        if (link == null || link.Input == null)
        {
            result = ErrorReply("usb_disconnected");
        }
        else if (job.Operation == BoardOperation.None)
        {
            result = ErrorReply("unknown_method");
        }
        else if (job.Operation != BoardOperation.Login && !haveToken)
        {
            result = ErrorReply("auth_required");
        }
        else
        {
            status = Exchange(link, Encode(job.Method, job.Parameters, job.Operation != BoardOperation.Login),
                              out result, cancel, HostAgent.TransferMs);
            if (result != null)
                peer = true;
            if (job.Operation == BoardOperation.Login && Successful(result))
            {
                var data = CJson.Item(result, "data");
                var received = CJson.StringItem(data, "token");
                bool change = CJson.IsTrue(data, "must_change_password");
                var bytes = received != null ? Encoding.UTF8.GetBytes(received) : [];
                if (bytes.Length == 0 || bytes.Length >= TokenSize)
                {
                    result = ErrorReply("invalid_login_response");
                }
                else
                {
                    lock (gate)
                    {
                        CryptographicOperations.ZeroMemory(token);
                        bytes.CopyTo(token, 0);
                        tokenLength = bytes.Length;
                    }
                    result = change ? ErrorReply("password_change_required") : null;
                    if (!change)
                        status = AuthorizedGet(link, out result, cancel);
                }
                CryptographicOperations.ZeroMemory(bytes);
            }
            else if (job.Operation == BoardOperation.Password && Successful(result))
            {
                status = AuthorizedGet(link, out result, cancel);
            }
            else if (job.Operation == BoardOperation.Apply && Successful(result))
            {
                verifyAt = now() + 1400;
                verifyUntil = verifyAt + 12000;
                verifying = true;
            }
        }
        Complete(job, AsObject(result, "usb_timeout"));
        return status;
    }

    /// <summary>companion_ui_service: run a queued call, the reconnect check or the ping.</summary>
    public UsbResult Service(UsbLink? link, WaitHandle cancel)
    {
        if (link == null)
            Detach();
        BoardRequest? job = null;
        lock (gate)
        {
            if (requests.Count > 0)
                job = requests.Dequeue();
        }
        if (job != null)
            return RunOperation(link, job, cancel);

        long time = now();
        if (verifyUntil != 0 && time >= verifyAt)
        {
            if (time >= verifyUntil)
            {
                verifyAt = verifyUntil = 0;
                Complete(null, ErrorReply("usb_reconnect_timeout"));
            }
            else if (link != null && link.Input != null)
            {
                var status = AuthorizedGet(link, out var result, cancel);
                var data = CJson.Item(result, "data");
                var usb = CJson.Item(CJson.Item(data, "config"), "usb", out bool configured);
                var applied = CJson.Item(data, "applied_usb", out bool reported);
                if (Successful(result) && configured && reported && CJson.Equal(usb, applied))
                {
                    verifyAt = verifyUntil = 0;
                    Complete(null, AsObject(result, "usb_timeout"));
                }
                else
                {
                    verifyAt = now() + 650;
                }
                return status;
            }
            else
            {
                verifyAt = time + 400;
            }
        }
        if (link != null && link.Input != null && !peer && time >= nextPing)
        {
            var status = Exchange(link, Encode("ping", null, false), out var data, cancel, 400);
            peer = Successful(data);
            nextPing = time + 20000;
            return status == UsbResult.Lost ? status : UsbResult.Ok;
        }
        return UsbResult.Ok;
    }

    /// <summary>companion_ui_detach: keep the token only while usb.apply re-enumerates the board.</summary>
    public void Detach()
    {
        peer = false;
        nextPing = 0;
        if (verifyUntil == 0)
        {
            lock (gate)
            {
                CryptographicOperations.ZeroMemory(token);
                tokenLength = 0;
                loggedIn = false;
            }
        }
    }

    public long Deadline => verifyAt != 0 ? verifyAt : long.MaxValue;

    /// <summary>companion_ui_peer.</summary>
    public bool Peer => peer && verifyUntil == 0;
}
