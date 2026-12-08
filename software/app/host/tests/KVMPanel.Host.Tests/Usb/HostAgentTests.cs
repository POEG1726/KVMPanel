using System.Globalization;
using System.Text;
using System.Text.RegularExpressions;
using KVMPanel.Host.Core.Usb;

namespace KVMPanel.Host.Tests.Usb;

/// <summary>Port of host_agent_test in host_agent.c.</summary>
public partial class HostAgentTests
{
    [GeneratedRegex(@"^<(\d+):(\d+)/(\d+):")]
    private static partial Regex FragmentHeader();

    private static readonly UTF8Encoding Strict = new(false, true);

    /// <summary>Assemble an input report, dispatch the request, then receive and ACK each output fragment.</summary>
    private static string? Exchange(FixtureSources sources, string request, AgentSettings settings, uint parent, long deadline)
    {
        var packet = new byte[HostAgent.ReportSize];
        packet[0] = 4;
        Encoding.ASCII.GetBytes(request).CopyTo(packet, 1);
        if (!HostAgent.Request(packet, out var seq, out var method))
            return null;
        var reply = new byte[HostAgent.ReplyLimit + 1];
        int length = new HostAgent(sources).Reply(method, settings, parent, deadline, reply);
        uint total = HostAgent.Parts(length);
        var received = new List<byte>();
        for (uint part = 1; part <= total; ++part)
        {
            var payload = new byte[HostAgent.ReportSize];
            int bytes = HostAgent.Fragment(payload, seq, part, reply.AsSpan(0, length));
            var match = FragmentHeader().Match(Encoding.ASCII.GetString(payload, 0, Math.Min(bytes, 20)));
            Assert.True(bytes > 0 && bytes < HostAgent.ReportSize && match.Success);
            Assert.Equal(seq, uint.Parse(match.Groups[1].Value, CultureInfo.InvariantCulture));
            Assert.Equal(part, uint.Parse(match.Groups[2].Value, CultureInfo.InvariantCulture));
            Assert.Equal(total, uint.Parse(match.Groups[3].Value, CultureInfo.InvariantCulture));
            received.AddRange(payload.AsSpan(match.Length, bytes - match.Length).ToArray());
            Array.Clear(packet, 1, packet.Length - 1);
            Encoding.ASCII.GetBytes($"!{seq}:{part}").CopyTo(packet, 1);
            Assert.True(HostAgent.Ack(packet, seq, part));
            Assert.False(HostAgent.Ack(packet, seq, part + 1));
            Assert.False(HostAgent.Ack(packet, seq + 1, part));
        }
        Assert.Equal(length, received.Count);
        Assert.Equal(reply.AsSpan(0, length).ToArray(), received.ToArray());
        return Strict.GetString([.. received]);
    }

    [Fact]
    public void ClipboardIsOffByDefault() => Assert.False(HostAgent.ClipboardDefault);

    [Fact]
    public void HostAgentFixtures()
    {
        var sources = new FixtureSources();
        var settings = new AgentSettings(HostAgent.ClipboardDefault, "target", HostBclk.None);

        var reply = Exchange(sources, "?65535:info", settings, 0, 0)!;
        Assert.Contains("Test \\\"window\\\" 中文", reply);
        Assert.Contains("\"process\":\"test.exe\"", reply);
        Assert.Contains("\"cursor\":{\"x\":0.500000,\"y\":1.000000}", reply);
        Assert.Contains("\"scale\":1.50,\"primary\":false,\"captured\":true", reply);
        Assert.Equal("{\"ok\":true,\"data\":{\"foreground\":{\"title\":\"Test \\\"window\\\" 中文\",\"process\":\"test.exe\"}," +
                     "\"cursor\":{\"x\":0.500000,\"y\":1.000000},\"session\":\"unlocked\",\"displays\":[" +
                     "{\"id\":\"target\",\"name\":\"Second\",\"x\":-101,\"y\":0,\"width\":101,\"height\":101,\"scale\":1.50,\"primary\":false,\"captured\":true}," +
                     "{\"id\":\"primary\",\"name\":\"First\",\"x\":0,\"y\":0,\"width\":1920,\"height\":1080,\"scale\":1.00,\"primary\":true,\"captured\":false}]}}",
                     reply);

        Assert.Equal("{\"ok\":false,\"error\":\"host_feature_disabled\"}", Exchange(sources, "?0:clipboard", settings, 0, 0));
        Assert.Equal(0, sources.Reads);

        settings = settings with { Clipboard = true };
        Assert.Equal("{\"ok\":true,\"data\":{\"text\":\"first\\u000d\\u000a中文😀\",\"truncated\":false}}",
                     Exchange(sources, "?1:clipboard", settings, 0, 0));
        Assert.Equal(1, sources.Reads);

        sources.Large = true;
        reply = Exchange(sources, "?2:clipboard", settings, 0, 0)!;
        Assert.Equal(2, sources.Reads);
        Assert.EndsWith("\"truncated\":true}}", reply);
        Assert.True(Encoding.UTF8.GetByteCount(reply) >= HostAgent.ReplyLimit - 5);

        sources.State = HostSession.SecureDesktop;
        Assert.Contains("host_feature_disabled", Exchange(sources, "?3:clipboard", settings, 0, 0));
        Assert.Equal(2, sources.Reads);

        sources.State = HostSession.Unlocked;
        sources.LockOnRead = true;
        Assert.Contains("host_feature_disabled", Exchange(sources, "?4:clipboard", settings, 0, 0));
        Assert.Contains("\"foreground\":null,\"cursor\":null,\"session\":\"locked\"", Exchange(sources, "?5:info", settings, 0, 0));

        Assert.Equal("{\"ok\":true,\"data\":{}}", Exchange(sources, "?6:eject", settings, 17, 42));
        Assert.Contains("eject_device_ambiguous", Exchange(sources, "?7:eject", settings, 99, 42));
        Assert.Contains("eject_busy", Exchange(sources, "?8:eject", settings, 17, 0));

        Assert.Null(Exchange(sources, "?65536:info", settings, 0, 0));
        Assert.Null(Exchange(sources, "?0:info:unexpected", settings, 0, 0));

        settings = settings with
        {
            Bclk = new HostBclk("ok", 25, 100100, 0, 0x5591, true, true, false, false, true, false),
        };
        Assert.Equal("{\"ok\":true,\"data\":{\"state\":\"ok\",\"sitime_mhz\":100.100,\"fch_mhz\":null," +
                     "\"chip_id\":\"5591\",\"eclk1\":true,\"age_ms\":25,\"write_enabled\":false," +
                     "\"automatic\":false,\"monitoring\":true,\"busy\":false}}", Exchange(sources, "?9:bclk", settings, 0, 0));
        Assert.Contains("\"bclk\":{", Exchange(sources, "?10:info", settings, 0, 0));
        Assert.Contains("host_feature_disabled", Exchange(sources, "?11:bclkset", settings, 0, 0));

        settings = settings with
        {
            Bclk = new HostBclk("not_divider_mode", 25, 0, 0, 0x1033, true, true, false, false, true, false),
        };
        Assert.Equal("{\"ok\":true,\"data\":{\"state\":\"not_divider_mode\",\"sitime_mhz\":null,\"fch_mhz\":null," +
                     "\"chip_id\":\"1033\",\"eclk1\":true,\"age_ms\":25,\"write_enabled\":false," +
                     "\"automatic\":false,\"monitoring\":true,\"busy\":false}}", Exchange(sources, "?12:bclk", settings, 0, 0));
        Assert.Contains("\"bclk\":{\"state\":\"not_divider_mode\",\"sitime_mhz\":null", Exchange(sources, "?13:info", settings, 0, 0));
    }

    [Fact]
    public void BclkIsHiddenWithoutStatus()
    {
        var settings = new AgentSettings(false, "", HostBclk.None);
        var sources = new FixtureSources();
        Assert.Equal("{\"ok\":false,\"error\":\"host_feature_disabled\"}", Exchange(sources, "?1:bclk", settings, 0, 0));
        Assert.DoesNotContain("bclk", Exchange(sources, "?2:info", settings, 0, 0));
    }

    [Fact]
    public void RequestsAreStrict()
    {
        var packet = new byte[64];
        packet[0] = 4;
        Encoding.ASCII.GetBytes("?7:info").CopyTo(packet, 1);
        Assert.True(HostAgent.Request(packet, out var seq, out var method));
        Assert.Equal(7u, seq);
        Assert.Equal("info", method);
        packet[40] = 1; // bytes after the terminator must be zero
        Assert.False(HostAgent.Request(packet, out _, out _));
        packet[40] = 0;
        packet[0] = 3;
        Assert.False(HostAgent.Request(packet, out _, out _));
        packet[0] = 4;
        Array.Clear(packet, 1, 63);
        Encoding.ASCII.GetBytes("?7:Info").CopyTo(packet, 1);
        Assert.False(HostAgent.Request(packet, out _, out _));
        Array.Clear(packet, 1, 63);
        Encoding.ASCII.GetBytes("?7:").CopyTo(packet, 1);
        Assert.False(HostAgent.Request(packet, out _, out _));
    }

    [Fact]
    public void FragmentsUse48ByteChunks()
    {
        var reply = Encoding.ASCII.GetBytes(new string('x', 100));
        Assert.Equal(3u, HostAgent.Parts(reply.Length));
        Assert.Equal(0u, HostAgent.Parts(HostAgent.ReplyLimit + 1));
        var payload = new byte[64];
        int bytes = HostAgent.Fragment(payload, 65535, 3, reply);
        Assert.Equal("<65535:3/3:" + new string('x', 4), Encoding.ASCII.GetString(payload, 0, bytes));
        Assert.Equal(0, HostAgent.Fragment(payload, 65536, 1, reply));
        Assert.Equal(0, HostAgent.Fragment(payload, 1, 4, reply));
    }

    [Fact]
    public void MulDivRoundsLikeWindows()
    {
        Assert.Equal(500000, HostAgent.MulDiv(50, 1000000, 100));
        Assert.Equal(3, HostAgent.MulDiv(5, 1, 2));
        Assert.Equal(-3, HostAgent.MulDiv(-5, 1, 2));
        Assert.Equal(-1, HostAgent.MulDiv(1, 1, 0));
    }
}
