// Port of pc-telemetry usb.c: report framing, telemetry, announcements, host agent service and companion RPC.

using System.Globalization;
using System.Security.Cryptography;
using System.Text;
using KVMPanel.Host.Core.Telemetry;

namespace KVMPanel.Host.Core.Usb;

internal enum UsbResult { Ok, Interrupted, Lost }

/// <summary>The open HID link. Only the transmit thread uses it: it is the sole writer of output reports.</summary>
internal sealed class UsbLink(IHidDevice device, HostAgent agent, Func<long> now, Func<bool> companionPending) : IDisposable
{
    private const int ReportSize = HostAgent.ReportSize, ReportId = 3, ReportGapMs = 22,
                      CompanionInputId = 4, CompanionFragmentSize = 44;
    public const int ReplyLimit = HostAgent.ReplyLimit;
    /// <summary>Largest companion request kvmd accepts (a dashboard.publish with a 256 px cover); replies stay
    /// within <see cref="ReplyLimit"/>.</summary>
    public const int RequestLimit = 49152;

    private readonly byte[] pendingHost = new byte[ReportSize];
    private ushort companionSeq;
    private ulong session;
    private uint interval;
    private bool clipboard, bclk;
    private long nextHello, nextCaps;

    public uint Parent => device.Parent;
    /// <summary>usb_input_event: null without the agent's input reports.</summary>
    public WaitHandle? Input => device.Input;

    private static string I(FormattableString text) => text.ToString(CultureInfo.InvariantCulture);

    private bool Report(ReadOnlySpan<byte> payload)
    {
        Span<byte> packet = stackalloc byte[ReportSize];
        packet.Clear();
        packet[0] = ReportId;
        if (payload.Length > ReportSize - 1)
            return false;
        payload.CopyTo(packet[1..]);
        bool sent = device.Write(packet);
        CryptographicOperations.ZeroMemory(packet);
        return sent;
    }

    private bool Report(string ascii) => Report(Encoding.UTF8.GetBytes(ascii));

    private bool Hello() => Report(I($"!{session:x16}:{interval}"));

    /// <summary>usb_configure; <paramref name="bclkCapability"/> stands for the KVMPANEL_BCLK_CONTROL build.</summary>
    public void Configure(ulong session, uint interval, bool clipboard, bool bclkCapability = false)
    {
        if (this.session != session)
        {
            this.session = session;
            nextHello = nextCaps = 0;
        }
        this.interval = interval;
        this.clipboard = clipboard;
        bclk = bclkCapability;
    }

    public long AnnouncementDeadline => Input != null && nextCaps < nextHello ? nextCaps : nextHello;

    private static bool Signaled(WaitHandle handle) => handle.WaitOne(0);

    /// <summary>Wake at report boundaries so a queued request takes priority over another telemetry report.</summary>
    private UsbResult Gap(WaitHandle interrupt)
    {
        if (pendingHost[0] != 0 || companionPending())
            return UsbResult.Interrupted;
        var input = Input;
        int index = input != null ? WaitHandle.WaitAny([interrupt, input], ReportGapMs) : interrupt.WaitOne(ReportGapMs) ? 0 : WaitHandle.WaitTimeout;
        return index == WaitHandle.WaitTimeout ? UsbResult.Ok : UsbResult.Interrupted;
    }

    /// <summary>Pace housekeeping through the same single writer, even during a large telemetry batch.</summary>
    public UsbResult Announce(WaitHandle interrupt)
    {
        long time = now();
        if (Signaled(interrupt))
            return UsbResult.Interrupted;
        if (time >= nextHello)
        {
            if (!Hello())
                return UsbResult.Lost;
            nextHello = time + 1000;
            var gap = Gap(interrupt);
            if (gap != UsbResult.Ok)
                return gap;
        }
        if (Input != null && time >= nextCaps)
        {
            var caps = clipboard ? "^caps=info,clipboard,eject" : "^caps=info,eject";
            if (bclk)
                caps += ",bclk";
            if (!Report(caps))
                return UsbResult.Lost;
            nextCaps = time + HostAgent.CapabilitiesMs;
            return Gap(interrupt);
        }
        return UsbResult.Ok;
    }

    private UsbResult AfterTelemetry(WaitHandle interrupt)
    {
        var gap = Gap(interrupt);
        return gap == UsbResult.Ok ? Announce(interrupt) : gap;
    }

    private UsbResult ReadInput(Span<byte> packet, WaitHandle interrupt, long delay)
    {
        var input = Input;
        if (input == null)
            return UsbResult.Interrupted;
        int index = WaitHandle.WaitAny([interrupt, input], (int)Math.Clamp(delay, 0, int.MaxValue));
        if (index == WaitHandle.WaitTimeout || index == 0)
            return UsbResult.Interrupted;
        return device.Read(packet) ? UsbResult.Ok : UsbResult.Lost;
    }

    private UsbResult WaitAck(uint seq, uint part, WaitHandle interrupt, long limit)
    {
        long idle = now() + HostAgent.IdleMs;
        if (idle < limit)
            limit = idle;
        Span<byte> packet = stackalloc byte[ReportSize];
        long time;
        while ((time = now()) < limit)
        {
            var result = ReadInput(packet, interrupt, limit - time);
            if (result != UsbResult.Ok || HostAgent.Ack(packet, seq, part))
                return result;
        }
        return UsbResult.Interrupted;
    }

    /// <summary>Answer one board request ("?seq:method") with acknowledged fragments.</summary>
    public UsbResult ServiceAgent(AgentSettings settings, WaitHandle interrupt)
    {
        Span<byte> packet = stackalloc byte[ReportSize];
        UsbResult ready;
        if (pendingHost[0] != 0)
        {
            pendingHost.CopyTo(packet);
            pendingHost[0] = 0;
            ready = UsbResult.Ok;
        }
        else
        {
            ready = ReadInput(packet, interrupt, 0);
        }
        if (ready == UsbResult.Lost)
            return ready;
        if (ready != UsbResult.Ok || !HostAgent.Request(packet, out var seq, out var method))
            return UsbResult.Ok;
        long started = now();
        var reply = new byte[ReplyLimit + 1];
        int length = agent.Reply(method, settings, Parent, started + HostAgent.IdleMs - 50, reply);
        try
        {
            if (now() >= started + HostAgent.IdleMs)
                return UsbResult.Interrupted;
            uint parts = HostAgent.Parts(length);
            bool secret = method == "clipboard" && reply.AsSpan(0, length).StartsWith("{\"ok\":true"u8);
            Span<byte> payload = stackalloc byte[ReportSize];
            for (uint part = 1; part <= parts; ++part)
            {
                if (Signaled(interrupt) || now() >= started + HostAgent.TransferMs ||
                    (secret && agent.Sources.Session() != HostSession.Unlocked))
                    return UsbResult.Interrupted;
                int bytes = HostAgent.Fragment(payload, seq, part, reply.AsSpan(0, length));
                if (!Report(payload[..bytes]))
                    return UsbResult.Lost;
                var ack = WaitAck(seq, part, interrupt, started + HostAgent.TransferMs);
                if (ack != UsbResult.Ok)
                    return ack;
            }
            return UsbResult.Ok;
        }
        finally
        {
            CryptographicOperations.ZeroMemory(reply);
        }
    }

    /// <summary>Parse a bounded sequence or fragment number without scanning into fragment data.</summary>
    private static bool FragmentNumber(ReadOnlySpan<byte> text, ref int position, byte delimiter, out uint number)
    {
        number = 0;
        int p = position;
        uint value = 0, digits = 0;
        while (p != text.Length && text[p] >= '0' && text[p] <= '9' && digits < 5)
        {
            value = value * 10 + (uint)(text[p++] - '0');
            ++digits;
        }
        if (digits == 0 || value > ushort.MaxValue ||
            (delimiter != 0 ? p == text.Length || text[p] != delimiter : p != text.Length))
            return false;
        position = delimiter != 0 ? p + 1 : p;
        number = value;
        return true;
    }

    /// <summary>Read one companion frame and preserve any legacy host request for the main loop.</summary>
    private UsbResult CompanionRead(uint seq, byte kind, out uint part, out uint total, Span<byte> fragment,
                                    out int length, WaitHandle interrupt, long limit)
    {
        part = total = 0;
        length = 0;
        long idle = now() + HostAgent.IdleMs;
        if (idle < limit)
            limit = idle;
        Span<byte> packet = stackalloc byte[ReportSize];
        long time;
        while ((time = now()) < limit)
        {
            var result = ReadInput(packet, interrupt, limit - time);
            if (result != UsbResult.Ok)
                return result;
            if (packet[0] != CompanionInputId || packet[1] != kind)
            {
                if (packet[0] == CompanionInputId && packet[1] == '?' && pendingHost[0] == 0)
                    packet.CopyTo(pendingHost);
                continue;
            }
            int end = ReportSize;
            while (end > 2 && packet[end - 1] == 0)
                --end;
            var text = packet[..end];
            int p = 2;
            if (!FragmentNumber(text, ref p, (byte)':', out var received) || received != seq)
                continue;
            if (kind == '+')
            {
                if (FragmentNumber(text, ref p, 0, out part))
                    return UsbResult.Ok;
            }
            else if (FragmentNumber(text, ref p, (byte)'/', out part) &&
                     FragmentNumber(text, ref p, (byte)':', out total) && p != text.Length)
            {
                length = text.Length - p;
                text[p..].CopyTo(fragment);
                return UsbResult.Ok;
            }
        }
        return UsbResult.Interrupted;
    }

    /// <summary>Exchange one PC-initiated request; the reply bytes are written to reply[0..replyLength).</summary>
    public UsbResult CompanionRpc(ReadOnlySpan<byte> request, byte[] reply, out int replyLength,
                                  WaitHandle interrupt, int timeout)
    {
        int end = request.IndexOf((byte)0);
        if (end >= 0)
            request = request[..end];
        replyLength = 0;
        int length = request.Length;
        if (Input == null || length == 0 || length > RequestLimit || Signaled(interrupt))
            return UsbResult.Interrupted;
        long limit = now() + timeout;
        uint seq = ++companionSeq;
        uint parts = (uint)((length + CompanionFragmentSize - 1) / CompanionFragmentSize);
        Span<byte> payload = stackalloc byte[ReportSize];
        Span<byte> fragment = stackalloc byte[ReportSize];
        for (uint part = 1; part <= parts; ++part)
        {
            var head = Encoding.ASCII.GetBytes(I($">{seq}:{part}/{parts}:"));
            int offset = (int)(part - 1) * CompanionFragmentSize;
            int bytes = Math.Min(length - offset, CompanionFragmentSize);
            if (head.Length + bytes >= ReportSize)
                return UsbResult.Interrupted;
            head.CopyTo(payload);
            request.Slice(offset, bytes).CopyTo(payload[head.Length..]);
            var status = UsbResult.Interrupted;
            long time;
            while ((time = now()) < limit && !Signaled(interrupt))
            {
                if (!Report(payload[..(head.Length + bytes)]))
                {
                    status = UsbResult.Lost;
                    break;
                }
                long retryAt = Math.Min(limit, time + 300);
                uint accepted;
                do
                {
                    status = CompanionRead(seq, (byte)'+', out accepted, out _, fragment, out _, interrupt, retryAt);
                } while (status == UsbResult.Ok && accepted != part);
                // The board acknowledges a repeated part without re-running the RPC.
                if (status != UsbResult.Interrupted || pendingHost[0] != 0)
                    break;
            }
            CryptographicOperations.ZeroMemory(payload);
            if (status != UsbResult.Ok)
                return status;
        }
        uint total = 0;
        int used = 0;
        try
        {
            for (uint next = 1; total == 0 || next <= total;)
            {
                var ready = CompanionRead(seq, (byte)'=', out var part, out var reportedTotal, fragment, out var bytes,
                                          interrupt, limit);
                if (ready != UsbResult.Ok)
                    return ready;
                if (reportedTotal == 0 || reportedTotal > ReplyLimit || (total != 0 && total != reportedTotal) ||
                    part == 0 || part > reportedTotal || (part != next && part + 1 != next))
                    return UsbResult.Interrupted;
                total = reportedTotal;
                if (part == next)
                {
                    if (bytes > ReplyLimit - used)
                        return UsbResult.Interrupted;
                    fragment[..bytes].CopyTo(reply.AsSpan(used));
                    used += bytes;
                    ++next;
                }
                if (!Report(I($"@{seq}:{part}")))
                    return UsbResult.Lost;
            }
        }
        finally
        {
            CryptographicOperations.ZeroMemory(fragment);
        }
        reply[used] = 0;
        replyLength = used;
        // The final ACK uses EP0, so let the board read it before sending a new report.
        interrupt.WaitOne(ReportGapMs);
        return UsbResult.Ok;
    }

    /// <summary>Send a complete UTF-8 prefix within the HID report's payload.</summary>
    private static int LabelPrefix(ReadOnlySpan<byte> label, int capacity)
    {
        if (label.Length <= capacity)
            return label.Length;
        int count = capacity;
        while (count > 0 && (label[count] & 0xc0) == 0x80)
            --count;
        return count;
    }

    private UsbResult SendDeviceLabels(Sample sample, WaitHandle interrupt)
    {
        var metrics = sample.Metrics;
        for (int i = 0; i < metrics.Count; ++i)
        {
            var metric = metrics[i];
            int dot = metric.Id.LastIndexOf('.');
            if (metric.Label.Length == 0 || dot < 0)
                continue;
            var key = metric.Id[..dot];
            bool known = false;
            for (int j = 0; j < i; ++j)
            {
                var other = metrics[j];
                if (other.Label.Length > 0 && other.Id.Length > dot && other.Id[dot] == '.' &&
                    string.CompareOrdinal(other.Id, 0, metric.Id, 0, dot) == 0)
                {
                    known = true;
                    break;
                }
            }
            if (known || key.Length > ReportSize - 4)
                continue;
            var start = Encoding.UTF8.GetBytes(":" + key + "=");
            var label = Encoding.UTF8.GetBytes(metric.Label);
            int size = LabelPrefix(label, ReportSize - 1 - start.Length);
            var message = new byte[start.Length + size];
            start.CopyTo(message, 0);
            for (int j = 0; j < size; ++j)
            {
                byte c = label[j];
                message[start.Length + j] = c < 32 || c == 127 ? (byte)' ' : c;
            }
            if (!Report(message))
                return UsbResult.Lost;
            var gap = AfterTelemetry(interrupt);
            if (gap != UsbResult.Ok)
                return gap;
        }
        return UsbResult.Ok;
    }

    /// <summary>One telemetry line: "id=%.10g" or "id=null".</summary>
    internal static string TelemetryLine(Metric metric) =>
        metric.Id + "=" + (double.IsFinite(metric.Value) ? CJson.FormatG(metric.Value, 10) : "null");

    /// <summary>Pack "id=value" lines into reports, then the device labels when due.</summary>
    public UsbResult Send(Sample sample, bool sendLabels, WaitHandle interrupt)
    {
        Span<byte> message = stackalloc byte[ReportSize];
        int used = 0;
        // The gadget retains one control report, so leave time for its reader between reports.
        var gap = Gap(interrupt);
        if (gap != UsbResult.Ok)
            return gap;
        foreach (var metric in sample.Metrics)
        {
            var line = Encoding.UTF8.GetBytes(TelemetryLine(metric));
            if (line.Length == 0 || line.Length >= ReportSize)
                continue;
            if (used != 0 && used + 1 + line.Length >= ReportSize)
            {
                if (!Report(message[..used]))
                    return UsbResult.Lost;
                gap = AfterTelemetry(interrupt);
                if (gap != UsbResult.Ok)
                    return gap;
                used = 0;
            }
            if (used != 0)
                message[used++] = (byte)'\n';
            line.CopyTo(message[used..]);
            used += line.Length;
        }
        if (used != 0)
        {
            if (!Report(message[..used]))
                return UsbResult.Lost;
            gap = AfterTelemetry(interrupt);
            if (gap != UsbResult.Ok)
                return gap;
        }
        return sendLabels ? SendDeviceLabels(sample, interrupt) : UsbResult.Ok;
    }

    public void Dispose() => device.Dispose();
}
