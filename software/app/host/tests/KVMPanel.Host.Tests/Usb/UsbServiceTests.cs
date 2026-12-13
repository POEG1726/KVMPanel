using System.Collections.Concurrent;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using KVMPanel.Host.Core.Telemetry;
using KVMPanel.Host.Core.Usb;

namespace KVMPanel.Host.Tests.Usb;

/// <summary>The transmit thread end to end against a simulated board; nothing reaches real hardware.</summary>
public sealed class UsbServiceTests : IDisposable
{
    private const string Ticket = "0123456789abcdef0123456789abcdef";
    private readonly FakeBoard board = new();
    private readonly FakeContext context = new();
    private readonly FakePort port = new();
    private readonly string package = Path.Combine(Path.GetTempPath(), $"kvmpanel-service-{Guid.NewGuid():N}.tar");
    private int opened;

    private sealed class ScriptedBulk(Queue<string> replies) : IBulkTransfer
    {
        public List<byte[]> Writes { get; } = [];

        public int Transfer(bool sending, Span<byte> bytes, out int done, int timeout)
        {
            done = bytes.Length;
            if (sending)
            {
                Writes.Add(bytes.ToArray());
                return 0;
            }
            if (replies.Count == 0)
                return 1167;
            bytes.Clear();
            Encoding.ASCII.GetBytes(replies.Dequeue() + "\n").CopyTo(bytes);
            return 0;
        }

        public void Dispose() { }
    }

    private sealed class FakePort : IBulkPort
    {
        public ScriptedBulk? Bulk { get; set; }
        public string? OpenedAt { get; private set; }

        public IBulkTransfer? Open(string location, WaitHandle cancel, ref bool seen, UpdateResult result)
        {
            OpenedAt = location;
            seen = true;
            if (Bulk == null)
                UsbUpdate.Fail(result, "WinUSB update interface of this KVMPanel not found. Check the Download/COMM data connection.");
            return Bulk;
        }

        public bool NormalPresent(string location) => true;
        public string? Location(uint device) => device == 17 ? "PCIROOT(0)#PCI(0800)#USB(1)" : null;
    }

    public UsbServiceTests()
    {
        board.Handler = request => CJson.StringItem(request, "method") switch
        {
            "config.get" => new JsonObject { ["ok"] = true, ["data"] = new JsonObject { ["config"] = new JsonObject() } },
            "update.bulk" => new JsonObject { ["ok"] = true, ["data"] = new JsonObject { ["accepted"] = true, ["ticket"] = Ticket } },
            _ => new JsonObject { ["ok"] = true, ["data"] = new JsonObject() },
        };
    }

    public void Dispose() => File.Delete(package);

    private UsbService Create(bool connected = true) => new(context, new UsbDependencies
    {
        Open = () => connected && Interlocked.Increment(ref opened) == 1 ? board : null,
        Agent = new FixtureSources(),
        ActiveInstanceExists = () => false,
        Bulk = port,
    });

    private static void WaitFor(Func<bool> condition, int timeout = 15000)
    {
        long end = Environment.TickCount64 + timeout;
        while (!condition())
        {
            Assert.True(Environment.TickCount64 < end, "timed out");
            Thread.Sleep(10);
        }
    }

    [Fact]
    public async Task BoardCallRunsOnTheTransmitThread()
    {
        using var service = Create();
        service.Start();
        var result = await service.BoardCallAsync("config.get", null, CancellationToken.None).WaitAsync(TimeSpan.FromSeconds(15));
        Assert.Equal("{\"ok\":true,\"data\":{\"config\":{}}}", CJson.PrintString(result));
        WaitFor(() => service.Connected && service.Peer);
        var requests = board.Snapshot(board.Requests);
        Assert.Contains("{\"method\":\"config.get\"}", requests);
        Assert.DoesNotContain(requests, r => r.Contains("token", StringComparison.Ordinal));
        var reports = board.Snapshot(board.Reports);
        Assert.Contains(reports, r => r.StartsWith('!') && r.EndsWith(":1000", StringComparison.Ordinal));
        Assert.Contains("^caps=info,eject", reports);

        // Samples go out after the announcements.
        var sample = new Sample();
        sample.Begin(true);
        sample.Put("cpu.load", "CPU", 1);
        context.Latest = sample;
        context.Number = 1;
        context.Ready.Set();
        WaitFor(() => board.Snapshot(board.Reports).Contains("cpu.load=1"));
        WaitFor(() => board.Snapshot(board.Reports).Contains(":cpu=CPU"));

        // A settings change restarts the session with the new interval and capabilities.
        context.Settings = new HostLinkSettings(500, true, 2);
        service.Wake();
        WaitFor(() => board.Snapshot(board.Reports).Contains("^caps=info,clipboard,eject"));
        Assert.Contains(board.Snapshot(board.Reports), r => r.StartsWith('!') && r.EndsWith(":500", StringComparison.Ordinal));

        // The board's dashboard requests were published once the peer was known.
        WaitFor(() => board.Snapshot(board.Requests).Any(r => r.Contains("dashboard.publish", StringComparison.Ordinal)));

        service.Stop();
        Assert.True(board.Disposed);
        Assert.False(service.Connected);
    }

    [Fact]
    public async Task CallsFailWithoutBoardAndAfterStop()
    {
        using var service = Create(connected: false);
        service.Start();
        var result = await service.BoardCallAsync("config.get", null, CancellationToken.None).WaitAsync(TimeSpan.FromSeconds(15));
        Assert.Equal("{\"error\":\"usb_disconnected\"}", CJson.PrintString(result));
        service.Stop();
        result = await service.BoardCallAsync("config.get", null, CancellationToken.None);
        Assert.Equal("{\"error\":\"usb_disconnected\"}", CJson.PrintString(result));
    }

    [Fact]
    public async Task QueuedCallsAreCancelledOrFailedOnStop()
    {
        using var service = Create();
        using var cts = new CancellationTokenSource();
        var cancelled = service.BoardCallAsync("config.get", null, cts.Token);
        var queued = service.BoardCallAsync("config.get", null, CancellationToken.None);
        cts.Cancel();
        await Assert.ThrowsAnyAsync<OperationCanceledException>(() => cancelled);
        service.Stop();
        Assert.Equal("{\"error\":\"usb_disconnected\"}", CJson.PrintString(await queued));
    }

    [Fact]
    public void UpdateEnrollsOverHidAndUploadsOverBulk()
    {
        var bytes = new byte[1000];
        new Random(5).NextBytes(bytes);
        File.WriteAllBytes(package, bytes);
        var digest = Convert.ToHexStringLower(SHA256.HashData(bytes));
        port.Bulk = new ScriptedBulk(new Queue<string>(["KVMPANEL-BULK 1 READY", "SEND 262144", "ACK 1000", "INSTALLING", "OK"]));
        var stages = new ConcurrentQueue<string>();
        using var service = Create();
        service.UpdateChanged += progress => stages.Enqueue(progress.Stage);
        service.Start();
        WaitFor(() => service.Connected);
        service.StartUpdate(package);
        Assert.Throws<InvalidOperationException>(() => service.StartUpdate(package));
        WaitFor(() => !service.Update.Running);

        var update = service.Update;
        Assert.Equal("done", update.Stage);
        Assert.Equal(100, update.Percent);
        Assert.Equal("App update done. The board confirmed the new version started.\r\nKVMPanel is back in normal USB mode.", update.Message);
        Assert.False(update.RestorePending);
        Assert.Equal(["digest", "authorize", "connect", "upload", "verify", "install", "restore", "done"],
                     stages.Distinct().ToArray());
        Assert.Equal("PCIROOT(0)#PCI(0800)#USB(1)", port.OpenedAt);
        // Enrollment hands the HID link over: it is closed for the PID change.
        Assert.True(board.Disposed);
        var requests = board.Snapshot(board.Requests);
        Assert.Contains("{\"method\":\"update.bulk\"}", requests);
        Assert.DoesNotContain(requests, r => r.Contains("auth.", StringComparison.Ordinal));

        var writes = port.Bulk.Writes;
        Assert.Equal(4, writes.Count);
        Assert.Equal($"HELLO {Ticket}\n", Encoding.ASCII.GetString(writes[0]).TrimEnd('\0'));
        Assert.Equal($"BEGIN app 1000 {digest}\n", Encoding.ASCII.GetString(writes[1]).TrimEnd('\0'));
        Assert.Equal(1024, writes[2].Length);
        Assert.Equal(bytes, writes[2][..1000]);
        Assert.Equal(UsbUpdate.BlockCrc(bytes), BitConverter.ToUInt32(writes[2], 1000));
        Assert.Equal("CLOSE\n", Encoding.ASCII.GetString(writes[3]).TrimEnd('\0'));
    }

    [Fact]
    public void UpdateCanBeCancelledWhileWaitingForTheBoard()
    {
        File.WriteAllBytes(package, new byte[10]);
        using var service = Create(connected: false);
        service.Start();
        service.StartUpdate(package);
        WaitFor(() => service.Update.Stage == "authorize");
        service.CancelUpdate();
        WaitFor(() => !service.Update.Running);
        Assert.Equal("cancelled", service.Update.Stage);
        Assert.Equal("USB update cancelled.", service.Update.Message);
    }

    [Fact]
    public void UpdateInputIsCheckedFirst()
    {
        using var service = Create(connected: false);
        service.StartUpdate("firmware.zip");
        Assert.Equal("failed", service.Update.Stage);
        Assert.Equal("Choose an app package (.tar) or a system package (.kvs).", service.Update.Message);
        Assert.False(service.Update.Running);
    }
}
