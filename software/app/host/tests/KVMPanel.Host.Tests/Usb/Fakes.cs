using System.Globalization;
using System.Text;
using System.Text.Json.Nodes;
using KVMPanel.Host.Contracts;
using KVMPanel.Host.Core.Telemetry;
using KVMPanel.Host.Core.Usb;

namespace KVMPanel.Host.Tests.Usb;

/// <summary>Real time plus an adjustable offset, so waits still end if a test goes wrong.</summary>
internal sealed class FakeClock
{
    private long offset;
    public long Now() => Environment.TickCount64 + Interlocked.Read(ref offset);
    public void Advance(long ms) => Interlocked.Add(ref offset, ms);
}

/// <summary>The simulated Win32 providers of host_agent.c's fixtures.</summary>
internal sealed class FixtureSources : IAgentSources
{
    public HostSession State { get; set; } = HostSession.Unlocked;
    public int Reads { get; private set; }
    public bool Large { get; set; }
    public bool LockOnRead { get; set; }

    public HostSession Session() => State;

    public void Desktop(Desktop desktop)
    {
        desktop.Foreground = true;
        desktop.Title = "Test \"window\" 中文";
        desktop.Process = "test.exe";
        // KVM maps onto the primary display, here the second, scaled one left of the other.
        desktop.Displays.Add(new DisplayInfo("other", "First", 0, 0, 1920, 1080, 100, false));
        desktop.Displays.Add(new DisplayInfo("primary", "Second", -101, 0, 0, 101, 150, true));
        desktop.CursorValid = true;
        desktop.CursorX = -51;
        desktop.CursorY = 100;
    }

    public string? Clipboard(int capacity, out string text, out bool truncated)
    {
        ++Reads;
        truncated = false;
        if (Large)
        {
            var builder = new StringBuilder();
            for (int i = 0; i + 2 < capacity; i += 2)
                builder.Append("😀");
            text = builder.ToString();
        }
        else
        {
            text = "first\r\n中文😀";
        }
        if (LockOnRead)
            State = HostSession.Locked;
        return null;
    }

    public string? Eject(uint parent, long deadline) =>
        parent != 17 ? "eject_device_ambiguous" : deadline == 42 ? null : "eject_busy";
}

/// <summary>A board on the other end of the vendor HID collection: companion RPC, host agent ACKs, reports.</summary>
internal sealed class FakeBoard : IHidDevice
{
    private readonly object gate = new();
    private readonly Queue<byte[]> inputs = new();
    private readonly ManualResetEvent ready = new(false);
    private readonly SortedDictionary<uint, byte[]> parts = [];
    private byte[] reply = [];
    private uint replySeq, replyTotal;
    private readonly List<byte> agentReply = [];

    public bool Agent { get; set; } = true;
    public uint Parent { get; set; } = 17;
    public WaitHandle? Input => Agent ? ready : null;
    public int ReplyFragment { get; set; } = 40;
    /// <summary>Send every reply fragment twice, as a board repeating its last part.</summary>
    public bool RepeatFragments { get; set; }
    /// <summary>Answer each companion request; null sends no reply.</summary>
    public Func<JsonObject, JsonNode?> Handler { get; set; } = _ => new JsonObject { ["ok"] = true, ["data"] = new JsonObject() };
    /// <summary>Raised before the reply to a companion request, e.g. to inject a host request.</summary>
    public Action<JsonObject>? BeforeReply { get; set; }

    public List<string> Reports { get; } = [];
    public List<string> Requests { get; } = [];
    public List<string> AgentReplies { get; } = [];
    public bool Disposed { get; private set; }

    public List<string> Snapshot(List<string> list)
    {
        lock (gate)
            return [.. list];
    }

    public void Push(ReadOnlySpan<byte> body)
    {
        var packet = new byte[64];
        packet[0] = 4;
        body.CopyTo(packet.AsSpan(1));
        lock (gate)
        {
            inputs.Enqueue(packet);
            ready.Set();
        }
    }

    public void Push(string text) => Push(Encoding.UTF8.GetBytes(text));

    private static bool Header(ReadOnlySpan<byte> payload, out uint seq, out uint part, out uint total, out int data)
    {
        seq = part = total = 0;
        data = 0;
        var text = Encoding.ASCII.GetString(payload);
        int colon = text.IndexOf(':', 1), slash = text.IndexOf('/', colon + 1), second = text.IndexOf(':', slash + 1);
        if (colon < 0 || slash < 0 || second < 0)
            return false;
        seq = uint.Parse(text[1..colon], CultureInfo.InvariantCulture);
        part = uint.Parse(text[(colon + 1)..slash], CultureInfo.InvariantCulture);
        total = uint.Parse(text[(slash + 1)..second], CultureInfo.InvariantCulture);
        data = second + 1;
        return true;
    }

    private void SendReplyPart(uint part)
    {
        int offset = (int)(part - 1) * ReplyFragment;
        int size = Math.Min(ReplyFragment, reply.Length - offset);
        var head = Encoding.ASCII.GetBytes($"={replySeq}:{part}/{replyTotal}:");
        var body = new byte[head.Length + size];
        head.CopyTo(body, 0);
        reply.AsSpan(offset, size).CopyTo(body.AsSpan(head.Length));
        Push(body);
        if (RepeatFragments)
            Push(body);
    }

    public bool Write(ReadOnlySpan<byte> report)
    {
        Assert.Equal(64, report.Length);
        Assert.Equal(3, report[0]);
        var payload = report[1..];
        int end = payload.Length;
        while (end > 0 && payload[end - 1] == 0)
            --end;
        payload = payload[..end];
        JsonObject? request = null;
        lock (gate)
        {
            Reports.Add(Encoding.UTF8.GetString(payload));
            if (payload.Length > 0 && payload[0] == '>' && Header(payload, out var seq, out var part, out var total, out var data))
            {
                parts[part] = payload[data..].ToArray();
                Push($"+{seq}:{part}");
                if (parts.Count == total)
                {
                    var bytes = parts.Values.SelectMany(b => b).ToArray();
                    parts.Clear();
                    var text = Encoding.UTF8.GetString(bytes);
                    Requests.Add(text);
                    request = (JsonObject)JsonNode.Parse(text)!;
                    replySeq = seq;
                }
            }
            else if (payload.Length > 0 && payload[0] == '@')
            {
                var text = Encoding.ASCII.GetString(payload[1..]).Split(':');
                uint acked = uint.Parse(text[1], CultureInfo.InvariantCulture);
                if (uint.Parse(text[0], CultureInfo.InvariantCulture) == replySeq && acked < replyTotal)
                    SendReplyPart(acked + 1);
            }
            else if (payload.Length > 0 && payload[0] == '<' && Header(payload, out var agentSeq, out var agentPart, out var agentTotal, out var agentData))
            {
                agentReply.AddRange(payload[agentData..].ToArray());
                Push($"!{agentSeq}:{agentPart}");
                if (agentPart == agentTotal)
                {
                    AgentReplies.Add(Encoding.UTF8.GetString([.. agentReply]));
                    agentReply.Clear();
                }
            }
        }
        if (request != null)
        {
            BeforeReply?.Invoke(request);
            var answer = Handler(request);
            if (answer != null)
            {
                lock (gate)
                {
                    reply = CJson.Print(answer);
                    replyTotal = (uint)((reply.Length + ReplyFragment - 1) / ReplyFragment);
                    SendReplyPart(1);
                }
            }
        }
        return true;
    }

    public bool Read(Span<byte> packet)
    {
        lock (gate)
        {
            packet.Clear();
            if (inputs.Count > 0)
                inputs.Dequeue().CopyTo(packet);
            if (inputs.Count == 0)
                ready.Reset();
        }
        return true;
    }

    public void Dispose() => Disposed = true;
}

/// <summary>The host shell's side for UsbService and the card publisher.</summary>
internal sealed class FakeContext : IHostContext
{
    public HostLinkSettings Settings { get; set; } = new(1000, false, 1);
    public AutoResetEvent Ready { get; } = new(false);
    public WaitHandle SampleReady => Ready;
    public JsonNode? QuotaValue { get; set; }
    public JsonNode? ApplicationsValue { get; set; }
    public JsonNode? MediaValue { get; set; }
    public JsonNode? LlmValue { get; set; }
    public JsonNode? HardwareValue { get; set; }
    public List<string> MediaActions { get; } = [];
    public List<string> LlmActions { get; } = [];
    public Sample? Latest { get; set; }
    public ulong Number { get; set; }

    public ulong TryCopyLatest(Sample target, uint generation, ulong lastSent)
    {
        if (Latest == null || Number == lastSent || generation != Settings.Generation)
            return 0;
        target.CopyMetricsFrom(Latest);
        return Number;
    }

    public HostBclk Bclk() => HostBclk.None;
    public JsonNode? Quota() => QuotaValue?.DeepClone();
    public JsonNode? Applications() => ApplicationsValue?.DeepClone();
    public JsonNode? Media() => MediaValue?.DeepClone();
    public JsonNode? Llm() => LlmValue?.DeepClone();
    public JsonNode? Hardware() => HardwareValue?.DeepClone();
    public void MediaAction(string action) => MediaActions.Add(action);
    public void LlmAction(string action) => LlmActions.Add(action);
}
