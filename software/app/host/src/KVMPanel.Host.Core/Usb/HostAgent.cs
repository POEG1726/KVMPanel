// Port of pc-telemetry host_agent.c: requests the board sends to the PC over the vendor HID collection.

using System.Globalization;
using System.Text;
using KVMPanel.Host.Contracts;

namespace KVMPanel.Host.Core.Usb;

internal enum HostSession { Locked, Unlocked, SecureDesktop, Screensaver }

/// <summary>The C HostSettings: what the agent's replies depend on.</summary>
internal sealed record AgentSettings(bool Clipboard, string Monitor, HostBclk Bclk);

/// <summary>One desktop snapshot for the info reply.</summary>
internal sealed class Desktop
{
    public List<DisplayInfo> Displays { get; } = [];
    public bool DisplaysTruncated { get; set; }
    public int CursorX { get; set; }
    public int CursorY { get; set; }
    public bool CursorValid { get; set; }
    public bool Foreground { get; set; }
    public bool Truncated { get; set; }
    public string Title { get; set; } = "";
    public string Process { get; set; } = "";
}

/// <summary>The Win32 providers behind the agent; tests substitute fixtures.</summary>
internal interface IAgentSources
{
    HostSession Session();
    void Desktop(Desktop desktop);
    /// <summary>A bounded CF_UNICODETEXT snapshot of at most capacity - 1 UTF-16 units; returns an error code or null.</summary>
    string? Clipboard(int capacity, out string text, out bool truncated);
    string? Eject(uint parent, long deadline);
}

/// <summary>Bytes with the C append() semantics: an overflowing write marks the buffer full.</summary>
internal sealed class AgentJson(byte[] data, int capacity)
{
    public byte[] Data { get; } = data;
    public int Length { get; set; }
    public int Capacity { get; } = capacity;

    public AgentJson(int capacity) : this(new byte[capacity], capacity) { }

    public void Append(string text)
    {
        if (Length >= Capacity)
            return;
        int available = Capacity - Length;
        int count = Encoding.UTF8.GetByteCount(text);
        if (count >= available)
        {
            Length = Capacity;
            return;
        }
        Length += Encoding.UTF8.GetBytes(text, Data.AsSpan(Length));
    }

    public void Append(ReadOnlySpan<byte> bytes)
    {
        if (Length >= Capacity)
            return;
        if (bytes.Length >= Capacity - Length)
        {
            Length = Capacity;
            return;
        }
        bytes.CopyTo(Data.AsSpan(Length));
        Length += bytes.Length;
    }

    /// <summary>Write an escaped prefix while leaving room for the closing quote and caller's suffix.</summary>
    public bool String(string? value, int reserve)
    {
        if (value == null)
        {
            Append("null");
            return false;
        }
        Append("\"");
        bool truncated = false;
        Span<byte> encoded = stackalloc byte[6];
        for (int i = 0; i < value.Length;)
        {
            uint scalar = value[i++];
            if (scalar >= 0xd800 && scalar <= 0xdbff && i < value.Length && value[i] >= 0xdc00 && value[i] <= 0xdfff)
                scalar = 0x10000 + ((scalar - 0xd800) << 10) + (uint)(value[i++] - 0xdc00);
            else if (scalar >= 0xd800 && scalar <= 0xdfff)
                scalar = 0xfffd;
            int size;
            if (scalar == '"' || scalar == '\\')
            {
                encoded[0] = (byte)'\\';
                encoded[1] = (byte)scalar;
                size = 2;
            }
            else if (scalar < 32)
            {
                Encoding.ASCII.GetBytes($"\\u{scalar:x4}", encoded);
                size = 6;
            }
            else if (scalar < 0x80)
            {
                encoded[0] = (byte)scalar;
                size = 1;
            }
            else if (scalar < 0x800)
            {
                encoded[0] = (byte)(0xc0 | (scalar >> 6));
                encoded[1] = (byte)(0x80 | (scalar & 0x3f));
                size = 2;
            }
            else if (scalar < 0x10000)
            {
                encoded[0] = (byte)(0xe0 | (scalar >> 12));
                encoded[1] = (byte)(0x80 | ((scalar >> 6) & 0x3f));
                encoded[2] = (byte)(0x80 | (scalar & 0x3f));
                size = 3;
            }
            else
            {
                encoded[0] = (byte)(0xf0 | (scalar >> 18));
                encoded[1] = (byte)(0x80 | ((scalar >> 12) & 0x3f));
                encoded[2] = (byte)(0x80 | ((scalar >> 6) & 0x3f));
                encoded[3] = (byte)(0x80 | (scalar & 0x3f));
                size = 4;
            }
            if (Length + size + reserve + 2 > Capacity)
            {
                truncated = true;
                break;
            }
            encoded[..size].CopyTo(Data.AsSpan(Length));
            Length += size;
        }
        Append("\"");
        return truncated;
    }
}

internal sealed class HostAgent(IAgentSources sources)
{
    public const int ReportSize = 64, ReplyLimit = 16384, IdleMs = 2000, TransferMs = 10000,
                     CapabilitiesMs = 5000, MaxDisplays = 32;
    public const bool ClipboardDefault = false;
    /// <summary>Room for the longest decimal fragment header in a 63-byte payload.</summary>
    private const int Chunk = 48;

    private static readonly string[] SessionNames = ["locked", "unlocked", "secure_desktop", "screensaver"];

    public IAgentSources Sources { get; } = sources;

    private static string I(FormattableString text) => text.ToString(CultureInfo.InvariantCulture);

    private static int CaptureDisplay(List<DisplayInfo> displays, string configured)
    {
        int primary = 0;
        for (int i = 0; i < displays.Count; ++i)
        {
            if (configured.Length > 0 && string.Equals(displays[i].Id, configured, StringComparison.OrdinalIgnoreCase))
                return i;
            if (displays[i].Primary)
                primary = i;
        }
        return primary;
    }

    private static void DisplayJson(AgentJson output, DisplayInfo display, bool captured)
    {
        output.Append("{\"id\":");
        output.String(display.Id, 0);
        output.Append(",\"name\":");
        output.String(display.Name, 0);
        output.Append(I($",\"x\":{display.Left},\"y\":{display.Top},\"width\":{display.Right - display.Left},\"height\":{display.Bottom - display.Top},\"scale\":"));
        if (display.ScalePercent > 0)
            output.Append(I($"{display.ScalePercent / 100}.{display.ScalePercent % 100:00}"));
        else
            output.Append("null");
        output.Append(I($",\"primary\":{Bool(display.Primary)},\"captured\":{Bool(captured)}}}"));
    }

    private static string Bool(bool value) => value ? "true" : "false";

    /// <summary>Windows MulDiv (Wine's rounding): half away from zero, -1 on a zero divisor or overflow.</summary>
    internal static int MulDiv(int multiplicand, int multiplier, int divisor)
    {
        if (divisor == 0)
            return -1;
        long a = multiplicand, d = divisor;
        if (d < 0)
        {
            a = -a;
            d = -d;
        }
        long result = (a < 0) == (multiplier < 0) ? (a * multiplier + d / 2) / d : (a * multiplier - d / 2) / d;
        return result > 2147483647 || result < -2147483647 ? -1 : (int)result;
    }

    private static void CursorJson(AgentJson output, Desktop desktop, int capture)
    {
        if (!desktop.CursorValid || desktop.Displays.Count == 0)
        {
            output.Append("null");
            return;
        }
        var rect = desktop.Displays[capture];
        int px = desktop.CursorX, py = desktop.CursorY;
        if (!(px >= rect.Left && px < rect.Right && py >= rect.Top && py < rect.Bottom))
        {
            output.Append("null");
            return;
        }
        int width = rect.Right - rect.Left, height = rect.Bottom - rect.Top;
        int x = width > 1 ? MulDiv(px - rect.Left, 1000000, width - 1) : 0;
        int y = height > 1 ? MulDiv(py - rect.Top, 1000000, height - 1) : 0;
        output.Append(I($"{{\"x\":{x / 1000000}.{x % 1000000:000000},\"y\":{y / 1000000}.{y % 1000000:000000}}}"));
    }

    private static void BclkNumber(AgentJson output, uint khz) =>
        output.Append(khz != 0 ? I($"{khz / 1000}.{khz % 1000:000}") : "null");

    /// <summary>Serialize cached status for the read-only HID method and the existing info reply.</summary>
    private static void BclkJson(AgentJson output, HostBclk clock)
    {
        output.Append(I($"{{\"state\":\"{clock.State}\",\"sitime_mhz\":"));
        BclkNumber(output, clock.SitimeKhz);
        output.Append(",\"fch_mhz\":");
        BclkNumber(output, clock.FchKhz);
        output.Append(",\"chip_id\":");
        output.Append(clock.ChipId != 0 ? I($"\"{clock.ChipId:X4}\"") : "null");
        output.Append(I($",\"eclk1\":{(clock.CmosValid ? Bool(clock.Eclk1) : "null")},\"age_ms\":"));
        output.Append(clock.AgeMs != ulong.MaxValue ? clock.AgeMs.ToString(CultureInfo.InvariantCulture) : "null");
        output.Append(I($",\"write_enabled\":{Bool(clock.Armed)},\"automatic\":{Bool(clock.Automatic)},\"monitoring\":{Bool(clock.Monitoring)},\"busy\":{Bool(clock.Busy)}}}"));
    }

    private void InfoReply(AgentJson output, AgentSettings settings)
    {
        var desktop = new Desktop();
        Sources.Desktop(desktop);
        var session = Sources.Session();
        int capture = CaptureDisplay(desktop.Displays, settings.Monitor);
        bool truncated = desktop.Truncated || desktop.DisplaysTruncated;
        output.Append("{\"ok\":true,\"data\":{\"foreground\":");
        if (desktop.Foreground && session == HostSession.Unlocked)
        {
            output.Append("{\"title\":");
            output.String(desktop.Title.Length > 0 ? desktop.Title : null, 0);
            output.Append(",\"process\":");
            output.String(desktop.Process.Length > 0 ? desktop.Process : null, 0);
            output.Append("}");
        }
        else
        {
            output.Append("null");
        }
        if (session != HostSession.Unlocked)
            desktop.CursorValid = false;
        output.Append(",\"cursor\":");
        CursorJson(output, desktop, capture);
        output.Append(I($",\"session\":\"{SessionNames[(int)session]}\""));
        if (settings.Bclk.State != null)
        {
            output.Append(",\"bclk\":");
            BclkJson(output, settings.Bclk);
        }
        output.Append(",\"displays\":[");
        for (int i = 0; i < desktop.Displays.Count; ++i)
        {
            // Keep the captured display when the reply cannot fit a large layout.
            int index = i == 0 ? capture : i <= capture ? i - 1 : i;
            var item = new AgentJson(2560);
            DisplayJson(item, desktop.Displays[index], index == capture);
            if (item.Length >= item.Capacity || output.Length + item.Length + 30 >= output.Capacity)
            {
                truncated = true;
                break;
            }
            if (i != 0)
                output.Append(",");
            output.Append(item.Data.AsSpan(0, item.Length));
        }
        output.Append(truncated ? "],\"truncated\":true}}" : "]}}");
    }

    private string? ClipboardReply(AgentJson output, AgentSettings settings)
    {
        if (!settings.Clipboard || Sources.Session() != HostSession.Unlocked)
            return "host_feature_disabled";
        var error = Sources.Clipboard(ReplyLimit + 1, out var text, out var truncated);
        if (error != null)
            return error;
        if (Sources.Session() != HostSession.Unlocked)
            return "host_feature_disabled";
        output.Append("{\"ok\":true,\"data\":{\"text\":");
        truncated |= output.String(text, ",\"truncated\":false}}".Length);
        output.Append(I($",\"truncated\":{Bool(truncated)}}}}}"));
        return null;
    }

    /// <summary>Dispatch one request and return a complete UTF-8 reply in reply[0..length).</summary>
    public int Reply(string method, AgentSettings settings, uint parent, long deadline, byte[] reply)
    {
        var output = new AgentJson(reply, ReplyLimit + 1);
        string? error = null;
        if (method == "info")
        {
            InfoReply(output, settings);
        }
        else if (method == "bclk" && settings.Bclk.State != null)
        {
            output.Append("{\"ok\":true,\"data\":");
            BclkJson(output, settings.Bclk);
            output.Append("}");
        }
        else if (method == "clipboard")
        {
            error = ClipboardReply(output, settings);
        }
        else if (method == "eject")
        {
            error = Sources.Eject(parent, deadline);
            if (error == null)
                output.Append("{\"ok\":true,\"data\":{}}");
        }
        else
        {
            error = "host_feature_disabled";
        }
        if (output.Length >= output.Capacity)
            error = "reply_too_large";
        if (error != null)
        {
            output.Length = 0;
            output.Append(I($"{{\"ok\":false,\"error\":\"{error}\"}}"));
        }
        return output.Length;
    }

    /// <summary>Report ID 4 with a NUL-terminated text and zero padding; returns the text.</summary>
    private static bool WireReport(ReadOnlySpan<byte> packet, out ReadOnlySpan<byte> text)
    {
        text = default;
        if (packet[0] != 4)
            return false;
        var body = packet.Slice(1, ReportSize - 1);
        int end = body.IndexOf((byte)0);
        if (end < 0)
            end = body.Length;
        for (int i = end + 1; i < body.Length; ++i)
            if (body[i] != 0)
                return false;
        text = body[..end];
        return true;
    }

    private static bool Decimal(ReadOnlySpan<byte> text, ref int position, out uint value)
    {
        value = 0;
        if (position >= text.Length || text[position] < '0' || text[position] > '9')
            return false;
        uint n = 0;
        do
        {
            n = n * 10 + (uint)(text[position++] - '0');
            if (n > 65535)
                return false;
        } while (position < text.Length && text[position] >= '0' && text[position] <= '9');
        value = n;
        return true;
    }

    /// <summary>Parse "?seq:method" with a lowercase ASCII method.</summary>
    public static bool Request(ReadOnlySpan<byte> packet, out uint seq, out string method)
    {
        seq = 0;
        method = "";
        if (!WireReport(packet, out var text) || text.Length == 0 || text[0] != '?')
            return false;
        int p = 1;
        if (!Decimal(text, ref p, out seq) || p >= text.Length || text[p++] != ':' || p >= text.Length)
            return false;
        var name = text[p..];
        foreach (var c in name)
            if (c < 'a' || c > 'z')
                return false;
        method = Encoding.ASCII.GetString(name);
        return true;
    }

    /// <summary>Match "!seq:part" exactly.</summary>
    public static bool Ack(ReadOnlySpan<byte> packet, uint seq, uint part)
    {
        if (!WireReport(packet, out var text) || text.Length == 0 || text[0] != '!')
            return false;
        int p = 1;
        return Decimal(text, ref p, out var readSeq) && p < text.Length && text[p++] == ':' &&
               Decimal(text, ref p, out var readPart) && p == text.Length && readSeq == seq && readPart == part;
    }

    public static uint Parts(int length) => length <= ReplyLimit ? (uint)((length + Chunk - 1) / Chunk) : 0;

    /// <summary>Write "&lt;seq:part/total:" and the fragment into payload; returns its length or 0.</summary>
    public static int Fragment(Span<byte> payload, uint seq, uint part, ReadOnlySpan<byte> reply)
    {
        uint total = Parts(reply.Length);
        if (seq > 65535 || part == 0 || part > total)
            return 0;
        var header = Encoding.ASCII.GetBytes(I($"<{seq}:{part}/{total}:"));
        header.CopyTo(payload);
        int offset = (int)(part - 1) * Chunk;
        int size = Math.Min(reply.Length - offset, Chunk);
        reply.Slice(offset, size).CopyTo(payload[header.Length..]);
        return header.Length + size;
    }
}
