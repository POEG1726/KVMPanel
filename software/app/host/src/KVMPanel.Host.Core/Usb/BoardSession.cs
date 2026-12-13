// Port of the transport part of pc-telemetry companion_ui.c: board JSON-RPC over HID, the usb.apply
// reconnect check and the ping that detects a companion-capable board. The board trusts its USB host,
// so the calls carry no account token.

using System.Security.Cryptography;
using System.Text.Json.Nodes;
using KVMPanel.Host.Contracts;

namespace KVMPanel.Host.Core.Usb;

internal enum BoardOperation { None, Get, Save, Apply }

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
    private readonly object gate = new();
    private readonly Queue<BoardRequest> requests = new();
    // These fields belong to the transmit thread.
    private bool peer;
    private long nextPing, verifyAt, verifyUntil;
    private volatile bool verifying;
    private int reconnected;

    /// <summary>A board reply after usb.apply: the verify loop's config.get result or usb_reconnect_timeout.</summary>
    public event Action<JsonObject>? Reconnected;

    public BoardStatus Status => new(verifying, Volatile.Read(ref reconnected));

    public static BoardOperation OperationOf(string method) => method switch
    {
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

    /// <summary>Serialize the request as the C settings window built it.</summary>
    private static byte[] Encode(string method, JsonObject? parameters)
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

    private static UsbResult ReadConfig(UsbLink link, out JsonNode? result, WaitHandle cancel) =>
        Exchange(link, Encode("config.get", null), out result, cancel, HostAgent.TransferMs);

    private void Complete(BoardRequest? request, JsonObject result)
    {
        if (request == null)
        {
            verifying = false;
            if (Successful(result))
                Interlocked.Increment(ref reconnected);
        }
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
        if (link == null || link.Input == null)
        {
            result = ErrorReply("usb_disconnected");
        }
        else if (job.Operation == BoardOperation.None)
        {
            result = ErrorReply("unknown_method");
        }
        else
        {
            status = Exchange(link, Encode(job.Method, job.Parameters), out result, cancel, HostAgent.TransferMs);
            if (result != null)
                peer = true;
            if (job.Operation == BoardOperation.Apply && Successful(result))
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
                var status = ReadConfig(link, out var result, cancel);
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
            var status = Exchange(link, Encode("ping", null), out var data, cancel, 400);
            peer = Successful(data);
            nextPing = time + 20000;
            return status == UsbResult.Lost ? status : UsbResult.Ok;
        }
        return UsbResult.Ok;
    }

    /// <summary>companion_ui_detach: the board is pinged again once it is back.</summary>
    public void Detach()
    {
        peer = false;
        nextPing = 0;
    }

    public long Deadline => verifyAt != 0 ? verifyAt : long.MaxValue;

    /// <summary>companion_ui_peer.</summary>
    public bool Peer => peer && verifyUntil == 0;
}
