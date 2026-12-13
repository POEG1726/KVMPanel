using System.Text;
using System.Text.Json.Nodes;
using KVMPanel.Host.Core.Telemetry;
using KVMPanel.Host.Core.Usb;

namespace KVMPanel.Host.Tests.Usb;

/// <summary>usb.c's framing: companion fragments, host agent replies, telemetry and announcements.</summary>
public sealed class UsbLinkTests : IDisposable
{
    private readonly FakeBoard board = new();
    private readonly FakeClock clock = new();
    private readonly ManualResetEvent cancel = new(false);
    private readonly FixtureSources sources = new();
    private readonly UsbLink link;

    public UsbLinkTests() => link = new UsbLink(board, new HostAgent(sources), clock.Now, () => false);

    public void Dispose() => cancel.Dispose();

    private (UsbResult Result, string Reply) Rpc(string request)
    {
        var reply = new byte[UsbLink.ReplyLimit + 1];
        var result = link.CompanionRpc(Encoding.UTF8.GetBytes(request), reply, out var length, cancel, 6000);
        return (result, Encoding.UTF8.GetString(reply, 0, length));
    }

    [Fact]
    public void CompanionRequestIsFragmentedIn44ByteParts()
    {
        var request = "{\"method\":\"config.patch\",\"patch\":{\"panel\":{\"language\":\"中文-zh\",\"brightness\":80}}}";
        int length = Encoding.UTF8.GetByteCount(request), parts = (length + 43) / 44;
        Assert.True(parts > 1);
        var answer = new JsonObject { ["ok"] = true, ["data"] = new JsonObject { ["text"] = new string('y', 150) } };
        board.Handler = _ => answer;
        var (result, reply) = Rpc(request);
        Assert.Equal(UsbResult.Ok, result);
        Assert.Equal(CJson.PrintString(answer), reply);
        Assert.Equal([request], board.Requests);

        // Fragments may split UTF-8 characters, so the board reassembles raw bytes; check headers here.
        var reports = board.Snapshot(board.Reports);
        Assert.Equal(Enumerable.Range(1, parts).Select(p => $">1:{p}/{parts}:"),
                     reports.Where(r => r.StartsWith('>')).Select(r => r[..r.IndexOf(':', 3)] + ":"));
        Assert.StartsWith($">1:1/{parts}:{{\"method\"", reports[0]);
        int replyParts = (CJson.Print(answer).Length + 39) / 40;
        Assert.Equal(Enumerable.Range(1, replyParts).Select(p => $"@1:{p}"),
                     reports.Where(r => r.StartsWith('@')));
    }

    [Fact]
    public void RepeatedReplyFragmentsAreAckedButNotAppended()
    {
        board.RepeatFragments = true;
        var answer = new JsonObject { ["ok"] = true, ["data"] = new JsonObject { ["n"] = new string('z', 90) } };
        board.Handler = _ => answer;
        var (result, reply) = Rpc("{\"method\":\"ping\"}");
        Assert.Equal(UsbResult.Ok, result);
        Assert.Equal(CJson.PrintString(answer), reply);
        var acks = board.Snapshot(board.Reports).Where(r => r.StartsWith('@')).ToList();
        Assert.True(acks.Count > 3);
    }

    [Fact]
    public void RequestsUpTo48KiBAreSentAndLargerOnesRefused()
    {
        string Padded(int size) => "{\"method\":\"ping\",\"pad\":\"" + new string('x', size - 26) + "\"}";
        var largest = Padded(UsbLink.RequestLimit);
        Assert.Equal(UsbLink.RequestLimit, Encoding.UTF8.GetByteCount(largest));
        var (result, reply) = Rpc(largest);
        Assert.Equal(UsbResult.Ok, result);
        Assert.Equal("{\"ok\":true,\"data\":{}}", reply);
        Assert.Equal([largest], board.Snapshot(board.Requests));

        int reports = board.Snapshot(board.Reports).Count;
        Assert.Equal(UsbResult.Interrupted, Rpc(Padded(UsbLink.RequestLimit + 1)).Result);
        Assert.Equal(reports, board.Snapshot(board.Reports).Count);
    }

    [Fact]
    public void SequenceNumbersAdvancePerRequest()
    {
        Rpc("{\"method\":\"ping\"}");
        Rpc("{\"method\":\"ping\"}");
        Assert.Contains(">2:1/1:{\"method\":\"ping\"}", board.Snapshot(board.Reports));
    }

    [Fact]
    public void NoReplyIsInterruptedAndEmptyRequestIsRefused()
    {
        board.Handler = _ => null;
        var started = Environment.TickCount64;
        var (result, _) = Rpc("{\"method\":\"ping\"}");
        Assert.Equal(UsbResult.Interrupted, result);
        Assert.True(Environment.TickCount64 - started < 5000);
        Assert.Equal(UsbResult.Interrupted, Rpc("").Result);
        board.Agent = false;
        Assert.Equal(UsbResult.Interrupted, Rpc("{\"method\":\"ping\"}").Result);
    }

    [Fact]
    public void HostRequestDuringRpcIsServedAfterwards()
    {
        board.BeforeReply = _ => board.Push("?9:clipboard");
        var (result, _) = Rpc("{\"method\":\"ping\"}");
        Assert.Equal(UsbResult.Ok, result);
        Assert.Equal(UsbResult.Ok, link.ServiceAgent(new AgentSettings(false, "", HostBclk.None), cancel));
        Assert.Equal(["{\"ok\":false,\"error\":\"host_feature_disabled\"}"], board.Snapshot(board.AgentReplies));
        Assert.Contains("<9:1/1:{\"ok\":false,\"error\":\"host_feature_disabled\"}", board.Snapshot(board.Reports));
    }

    [Fact]
    public void AgentRepliesAreFragmentedAndAcked()
    {
        board.Push("?3:clipboard");
        Assert.Equal(UsbResult.Ok, link.ServiceAgent(new AgentSettings(false, "", HostBclk.None), cancel));
        Assert.Equal(["{\"ok\":false,\"error\":\"host_feature_disabled\"}"], board.Snapshot(board.AgentReplies));
        Assert.Equal(["<3:1/1:{\"ok\":false,\"error\":\"host_feature_disabled\"}"], board.Snapshot(board.Reports));

        board.Push("?4:info");
        Assert.Equal(UsbResult.Ok, link.ServiceAgent(new AgentSettings(false, "target", HostBclk.None), cancel));
        var info = board.Snapshot(board.AgentReplies)[1];
        Assert.StartsWith("{\"ok\":true,\"data\":{\"foreground\":", info);
        Assert.True(board.Snapshot(board.Reports).Count(r => r.StartsWith("<4:", StringComparison.Ordinal)) > 1);
    }

    [Fact]
    public void AnnouncementsSendHelloThenCapabilities()
    {
        link.Configure(0x1234, 1000, false);
        Assert.Equal(UsbResult.Ok, link.Announce(cancel));
        Assert.Equal(["!0000000000001234:1000", "^caps=info,eject"], board.Snapshot(board.Reports));
        Assert.Equal(UsbResult.Ok, link.Announce(cancel));
        Assert.Equal(2, board.Snapshot(board.Reports).Count);
        link.Configure(0x1235, 500, true);
        Assert.Equal(UsbResult.Ok, link.Announce(cancel));
        Assert.Equal(["!0000000000001235:500", "^caps=info,clipboard,eject"], board.Snapshot(board.Reports)[2..]);
        link.Configure(0x1235, 500, true, bclkCapability: true);
        clock.Advance(5000);
        Assert.Equal(UsbResult.Ok, link.Announce(cancel));
        Assert.Equal(["!0000000000001235:500", "^caps=info,clipboard,eject,bclk"], board.Snapshot(board.Reports)[4..]);
        cancel.Set();
        Assert.Equal(UsbResult.Interrupted, link.Announce(cancel));
    }

    [Fact]
    public void TelemetryIsPackedIntoReportsWithLabels()
    {
        link.Configure(1, 1000, false);
        link.Announce(cancel);
        var sample = new Sample();
        sample.Begin(true);
        sample.Put("cpu.load", "CPU", 12.5);
        sample.Put("cpu.temp", null, double.NaN);
        sample.DeviceMetric("gpu", 0x0123456789abcdef, "temp", "RTX\t5090 显卡", 61.25);
        sample.DeviceMetric("gpu", 0x0123456789abcdef, "load", "RTX\t5090 显卡", 0.1);
        sample.Put("mem.used", null, 123456789012);
        var before = board.Snapshot(board.Reports).Count;
        Assert.Equal(UsbResult.Ok, link.Send(sample, true, cancel));
        var reports = board.Snapshot(board.Reports)[before..];
        Assert.Equal([
            "cpu.load=12.5\ncpu.temp=null\ngpu.0123456789abcdef.temp=61.25",
            "gpu.0123456789abcdef.load=0.1\nmem.used=1.23456789e+11",
            ":cpu=CPU",
            ":gpu.0123456789abcdef=RTX 5090 显卡",
        ], reports);
    }

    [Fact]
    public void LongLabelsAreCutOnCharacterBoundaries()
    {
        var sample = new Sample();
        sample.Begin(true);
        sample.Put("disk.0123456789abcdef.temp", new string('中', 30), 1);
        Assert.Equal(UsbResult.Ok, link.Send(sample, true, cancel));
        var label = board.Snapshot(board.Reports).Single(r => r.StartsWith(':'));
        Assert.Equal(":disk.0123456789abcdef=" + new string('中', 13), label);
    }

    [Theory]
    [InlineData(12.5, "12.5")]
    [InlineData(0.1, "0.1")]
    [InlineData(100.0, "100")]
    [InlineData(1e-5, "1e-05")]
    [InlineData(-0.0, "-0")]
    [InlineData(3.14159265358979, "3.141592654")]
    [InlineData(9999999999.0, "9999999999")]
    [InlineData(99999999999.0, "1e+11")]
    [InlineData(0.0001, "0.0001")]
    public void ValuesUseTenSignificantDigits(double value, string text) =>
        Assert.Equal(text, CJson.FormatG(value, 10));
}
