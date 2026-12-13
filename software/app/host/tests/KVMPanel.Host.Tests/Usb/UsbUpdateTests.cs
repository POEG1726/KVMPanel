using System.Text;
using KVMPanel.Host.Core.Usb;

namespace KVMPanel.Host.Tests.Usb;

/// <summary>Verify the outgoing record and return the kit's next padded mock response (usb_update.c's BulkFixture).</summary>
internal sealed class BulkFixture(byte[] data, string?[] replies, bool retry = false, bool badPadding = false) : IBulkTransfer
{
    private const int Packet = UsbUpdate.BulkPacket, Chunk = UsbUpdate.BulkChunk;

    public int Reads { get; private set; }
    public int Writes { get; private set; }
    public UpdateStage Stage { get; set; }
    public int Percent { get; set; }

    private static bool ZeroPadding(ReadOnlySpan<byte> bytes) => !bytes.ContainsAnyExcept((byte)0);

    private static bool Control(ReadOnlySpan<byte> buffer, string message)
    {
        var text = Encoding.ASCII.GetBytes(message);
        return buffer.Length == Packet && buffer.StartsWith(text) && ZeroPadding(buffer[text.Length..]);
    }

    public int Transfer(bool sending, Span<byte> bytes, out int done, int timeout)
    {
        done = 0;
        if (!sending)
        {
            var reply = replies[Reads];
            if (reply == null)
                return 1167; // ERROR_DEVICE_NOT_CONNECTED
            if (bytes.Length != Packet)
                return 13; // ERROR_INVALID_DATA
            bytes.Clear();
            Encoding.ASCII.GetBytes(reply).CopyTo(bytes);
            if (badPadding && Reads == 2)
                bytes[Packet - 1] = 1;
            ++Reads;
        }
        else
        {
            int kind = Writes;
            bool valid = false;
            if (kind == 0)
            {
                valid = Control(bytes, "HELLO 0123456789abcdef0123456789abcdef\n");
            }
            else if (kind == 1)
            {
                valid = Control(bytes, "BEGIN app 262146 bd2a520b1ecee753edac625d064d2b09209849e0a97482109e9d2442b7815b2c\n");
            }
            else if (kind == 2 || (kind == 3 && retry))
            {
                byte[] crc = [0xf6, 0xbf, 0x90, 0xc7];
                valid = bytes.Length == Chunk + Packet && bytes[..Chunk].SequenceEqual(data.AsSpan(0, Chunk)) &&
                        bytes.Slice(Chunk, 4).SequenceEqual(crc) && ZeroPadding(bytes.Slice(Chunk + 4, Packet - 4));
            }
            else if (kind == (retry ? 4 : 3))
            {
                byte[] tail = [0x13, 0x03, 0xd7, 0x02, 0x3f, 0xb9];
                valid = bytes.Length == Packet && bytes[..tail.Length].SequenceEqual(tail) && ZeroPadding(bytes[tail.Length..]);
            }
            else if (kind == (retry ? 5 : 4))
            {
                valid = Control(bytes, "CLOSE\n");
            }
            if (!valid)
                return 13;
            ++Writes;
        }
        done = bytes.Length;
        return 0;
    }

    public void Dispose() { }
}

/// <summary>Port of usb_update_test in usb_update.c: the high-speed wire against a scripted USB receiver.</summary>
public sealed class UsbUpdateTests : IDisposable
{
    private const string Ticket = "0123456789abcdef0123456789abcdef";
    private readonly string path = Path.Combine(Path.GetTempPath(), $"kvmpanel-update-{Guid.NewGuid():N}.tar");
    private readonly byte[] data = new byte[UsbUpdate.BulkChunk + 2];
    private readonly ManualResetEvent cancel = new(false);

    public UsbUpdateTests()
    {
        for (int i = 0; i < UsbUpdate.BulkChunk; ++i)
            data[i] = (byte)i;
        data[UsbUpdate.BulkChunk] = 0x13;
        data[UsbUpdate.BulkChunk + 1] = 0x03;
        File.WriteAllBytes(path, data);
    }

    public void Dispose()
    {
        cancel.Dispose();
        File.Delete(path);
    }

    private PackageFile Open() => new()
    {
        File = File.OpenHandle(path),
        Type = UpdatePackage.App,
        Size = data.Length,
    };

    private bool Run(PackageFile file, byte[] frame, BulkFixture fixture, out UpdateResult result)
    {
        result = new UpdateResult();
        var link = new BulkLink(fixture, cancel);
        file.Position = 0;
        bool ok = UsbUpdate.Hello(link, Encoding.ASCII.GetBytes(Ticket), result) &&
                  UsbUpdate.Upload(link, file, frame, (stage, percent) => { fixture.Stage = stage; fixture.Percent = percent; }, result);
        UsbUpdate.FinishBulk(link);
        return ok;
    }

    [Fact]
    public void PackagesAndCrc()
    {
        Assert.Equal(UpdatePackage.App, UsbUpdate.Package("应用.TAR"));
        Assert.Equal(UpdatePackage.System, UsbUpdate.Package("system.kvs"));
        Assert.Equal(UpdatePackage.Unknown, UsbUpdate.Package("app.tar.gz"));
        Assert.Equal(UpdatePackage.Unknown, UsbUpdate.Package(@"C:\dir.tar\file"));
        Assert.Equal(0xcbf43926u, UsbUpdate.BlockCrc("123456789"u8));
    }

    [Fact]
    public void TransferFixtures()
    {
        using var file = Open();
        var frame = new byte[UsbUpdate.FrameSize(UsbUpdate.BulkChunk)];
        var result = new UpdateResult();
        UpdateStage stage = UpdateStage.Restore;
        int percent = -1;
        Assert.True(UsbUpdate.DigestFile(file, cancel, (s, p) => { stage = s; percent = p; }, result));
        Assert.Equal(UpdateStage.Digest, stage);
        Assert.Equal(100, percent);
        Assert.Equal("bd2a520b1ecee753edac625d064d2b09209849e0a97482109e9d2442b7815b2c", file.Digest);

        // A NAK for the current offset resends the same frame once; STC is decoded before OK.
        var fixture = new BulkFixture(data, ["KVMPANEL-BULK 1 READY\n", "SEND 262144\n", "NAK 0\n", "ACK 262144\n",
            "ACK 262146\n", "INSTALLING\n", "STC outdated 0103 0102\n", "OK\n", null], retry: true);
        Assert.True(Run(file, frame, fixture, out result));
        Assert.False(result.Uncertain);
        Assert.Equal(6, fixture.Writes);
        Assert.Equal(UpdateStage.Install, fixture.Stage);
        Assert.Equal(100, fixture.Percent);
        Assert.Contains("system image 1.3, board 1.2", result.Stc);
        Assert.Equal("STC · system expects a newer version (system image 1.3, board 1.2)", result.Stc);

        // Losing the link before the last frame is certain to have failed.
        fixture = new BulkFixture(data, ["KVMPANEL-BULK 1 READY\n", "SEND 262144\n", null]);
        Assert.False(Run(file, frame, fixture, out result));
        Assert.False(result.Uncertain);
        Assert.Equal(3, fixture.Writes);
        Assert.Contains("disconnected", result.Message);
        Assert.Equal("USB update interface disconnected or I/O failed (Windows 1167).", result.Message);

        // Losing it after the last frame leaves the outcome uncertain.
        string?[] lateLoss = ["KVMPANEL-BULK 1 READY\n", "SEND 262144\n", "ACK 262144\n", "ACK 262146\n", "INSTALLING\n", null];
        fixture = new BulkFixture(data, lateLoss);
        Assert.False(Run(file, frame, fixture, out result));
        Assert.True(result.Uncertain);
        Assert.Equal(4, fixture.Writes);
        Assert.Equal(UpdateStage.Install, fixture.Stage);

        fixture = new BulkFixture(data, lateLoss, badPadding: true);
        Assert.False(Run(file, frame, fixture, out result));
        Assert.False(result.Uncertain);
        Assert.Equal(3, fixture.Writes);
        Assert.Contains("padding", result.Message);

        fixture = new BulkFixture(data, ["KVMPANEL-BULK 1 READY\n", "SEND 262144\n", "ACK 262144\n", "ACK 262146\n",
            "INSTALLING\n", "ERR install\n", null]);
        Assert.False(Run(file, frame, fixture, out result));
        Assert.False(result.Uncertain);
        Assert.Equal(5, fixture.Writes);
        Assert.Contains("Installation failed", result.Message);
        Assert.Equal("Installation failed on the board. Check the board log.", result.Message);
    }

    [Fact]
    public void ShortTailIsPaddedAndCancelStops()
    {
        Assert.Equal(512, UsbUpdate.FrameSize(2));
        Assert.Equal(UsbUpdate.BulkChunk + 512, UsbUpdate.FrameSize(UsbUpdate.BulkChunk));
        Assert.Equal(512, UsbUpdate.FrameSize(508));
        Assert.Equal(1024, UsbUpdate.FrameSize(509));

        using var file = Open();
        var result = new UpdateResult();
        cancel.Set();
        Assert.False(UsbUpdate.DigestFile(file, cancel, (_, _) => { }, result));
        Assert.Equal("USB update cancelled.", result.Message);
        result.Uncertain = true;
        var link = new BulkLink(new BulkFixture(data, ["OK\n"]), cancel);
        Assert.False(UsbUpdate.Hello(link, Encoding.ASCII.GetBytes(Ticket), result));
        Assert.Equal("Stopped waiting for the board's reply.", result.Message);
    }

    [Fact]
    public void BadTicketAndStcVariants()
    {
        var result = new UpdateResult();
        var link = new BulkLink(new BulkFixture(data, [null]), cancel);
        Assert.False(UsbUpdate.Hello(link, Encoding.ASCII.GetBytes("0123456789ABCDEF0123456789abcdef"), result));
        Assert.Equal("The board returned an invalid USB update ticket.", result.Message);

        Assert.Equal("STC · versions match", UsbUpdate.StcStatus("STC current - -", ""));
        Assert.Equal("STC · cannot read the board version (system image 1.3, board —)", UsbUpdate.StcStatus("STC read_failed 0103 zz", ""));
        Assert.Equal("old", UsbUpdate.StcStatus("STC current 0103", "old"));
        Assert.Equal("old", UsbUpdate.StcStatus("STC current 0103 0102 x", "old"));
        Assert.Equal("old", UsbUpdate.StcStatus("STC unknown 0103 0102", "old"));
    }
}
