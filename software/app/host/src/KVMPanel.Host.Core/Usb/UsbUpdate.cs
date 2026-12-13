// Port of pc-telemetry usb_update.c: the WinUSB (Download/COMM) update protocol.

using System.Globalization;
using System.Security.Cryptography;
using System.Text;
using Microsoft.Win32.SafeHandles;
using static KVMPanel.Host.Core.Usb.UsbNative;

namespace KVMPanel.Host.Core.Usb;

internal enum UpdatePackage { Unknown, App, System }

internal enum UpdateStage { Digest, Authorize, Connect, Upload, Verify, Install, Restore }

internal sealed class UpdateResult
{
    public string Message { get; set; } = "";
    public string Stc { get; set; } = "";
    public bool Uncertain { get; set; }
    public bool RestorePending { get; set; }
}

internal sealed class UpdateAccess : IDisposable
{
    public const int TicketBytes = 33;

    public string Location { get; set; } = "";
    /// <summary>32 lowercase hex characters plus NUL; cleared after HELLO.</summary>
    public byte[] Ticket { get; } = new byte[TicketBytes];
    public bool MaySwitch { get; set; }

    public bool HasTicket => Ticket[0] != 0;

    public void Dispose() => CryptographicOperations.ZeroMemory(Ticket);
}

/// <summary>One bulk endpoint pair; returns a Win32 error code for each transfer.</summary>
internal interface IBulkTransfer : IDisposable
{
    int Transfer(bool sending, Span<byte> bytes, out int done, int timeout);
}

/// <summary>Opens the update interface and checks the restored normal device; tests substitute fakes.</summary>
internal interface IBulkPort
{
    /// <summary>Wait only for the enrolled board's WinUSB maintenance interface.</summary>
    IBulkTransfer? Open(string location, WaitHandle cancel, ref bool seen, UpdateResult result);
    /// <summary>Look for the same physical port restored to the ordinary KVMPanel PID.</summary>
    bool NormalPresent(string location);
    /// <summary>The DEVPKEY_Device_LocationPaths of a device, or null.</summary>
    string? Location(uint device);
}

internal sealed class PackageFile : IDisposable
{
    public SafeFileHandle? File { get; set; }
    public UpdatePackage Type { get; set; }
    public long Size { get; set; }
    public string Digest { get; set; } = "";
    public long Position { get; set; }

    public int Read(Span<byte> bytes)
    {
        int count = RandomAccess.Read(File!, bytes, Position);
        Position += count;
        return count;
    }

    public void Dispose() => File?.Dispose();
}

internal sealed class BulkLink(IBulkTransfer transfer, WaitHandle cancel)
{
    public IBulkTransfer Transfer { get; } = transfer;
    public WaitHandle Cancel { get; } = cancel;
    public bool Terminal { get; set; }
}

internal static class UsbUpdate
{
    public const int BulkPacket = 512, BulkChunk = 256 * 1024, BulkAttempts = 3, BulkDiscoveryMs = 55000,
        BulkFrameMs = 30000, BulkAppInstallMs = 120000, BulkSystemInstallMs = 30 * 60 * 1000, BulkRestoreMs = 75000;

    private static string I(FormattableString text) => text.ToString(CultureInfo.InvariantCulture);

    public static UpdatePackage Package(string path)
    {
        int dot = path.LastIndexOf('.');
        var suffix = dot >= 0 ? path[dot..] : "";
        if (string.Equals(suffix, ".tar", StringComparison.OrdinalIgnoreCase))
            return UpdatePackage.App;
        if (string.Equals(suffix, ".kvs", StringComparison.OrdinalIgnoreCase))
            return UpdatePackage.System;
        return UpdatePackage.Unknown;
    }

    private static bool Cancelled(WaitHandle handle) => handle.WaitOne(0);

    internal static bool Fail(UpdateResult failure, string message)
    {
        failure.Message = message;
        return false;
    }

    internal static bool FailWindows(UpdateResult failure, string message, int error) =>
        Fail(failure, I($"{message} (Windows {(uint)error})."));

    internal static bool FailCancelled(UpdateResult failure) =>
        Fail(failure, failure.Uncertain ? "Stopped waiting for the board's reply." : "USB update cancelled.");

    /// <summary>Transfer one complete padded record. A partial record never triggers retransmission.</summary>
    private static bool PacketIo(BulkLink link, bool sending, Span<byte> packet, int timeout, UpdateResult result)
    {
        if (Cancelled(link.Cancel))
            return FailCancelled(result);
        int error = link.Transfer.Transfer(sending, packet, out var done, timeout);
        if (error == ERROR_OPERATION_ABORTED && Cancelled(link.Cancel))
            return FailCancelled(result);
        if (error == ERROR_TIMEOUT || error == ERROR_SEM_TIMEOUT)
            return Fail(result, "Timed out waiting for the USB update reply.");
        if (error != ERROR_SUCCESS)
            return FailWindows(result, "USB update interface disconnected or I/O failed", error);
        if (done != packet.Length)
            return Fail(result, "USB update received an incomplete record.");
        return true;
    }

    private static bool SendLine(BulkLink link, ReadOnlySpan<byte> text, UpdateResult result)
    {
        var packet = new byte[BulkPacket];
        if (text.Length + 1 > packet.Length)
            return Fail(result, "USB update request too long.");
        text.CopyTo(packet);
        packet[text.Length] = (byte)'\n';
        bool sent = PacketIo(link, true, packet, BulkFrameMs, result);
        CryptographicOperations.ZeroMemory(packet);
        return sent;
    }

    private static readonly (string Code, string Message)[] Errors =
    [
        ("auth", "The board rejected the update ticket. Try again."),
        ("speed", "The board reports the link is not running at USB 2.0 High-Speed."),
        ("header", "The board rejected the update request format."),
        ("size", "The package exceeds the size the board allows."),
        ("busy", "The board is handling another update."),
        ("storage", "The board cannot store the package. Check free space."),
        ("receive", "The board did not receive the whole package."),
        ("checksum", "The board failed to verify the package."),
        ("package", "The board rejected the package contents."),
        ("install", "Installation failed on the board. Check the board log."),
        ("timeout", "The board timed out waiting for USB data."),
        ("cancelled", "The board cancelled the update."),
    ];

    /// <summary>Read a printable control line terminated by LF and padded to one high-speed packet.</summary>
    private static bool ExpectLine(BulkLink link, out string line, int timeout, UpdateResult result)
    {
        line = "";
        var packet = new byte[BulkPacket];
        if (!PacketIo(link, false, packet, timeout, result))
            return false;
        int end = Array.IndexOf(packet, (byte)'\n');
        if (end <= 0)
            return Fail(result, "USB update reply has no terminator.");
        for (int i = 0; i < end; ++i)
            if (packet[i] < 0x20 || packet[i] > 0x7e)
                return Fail(result, "USB update reply is malformed.");
        for (int i = end + 1; i < packet.Length; ++i)
            if (packet[i] != 0)
                return Fail(result, "USB update reply has bad padding.");
        line = Encoding.ASCII.GetString(packet, 0, end);
        if (!line.StartsWith("ERR ", StringComparison.Ordinal))
            return true;

        link.Terminal = true;
        result.Uncertain = false;
        foreach (var (code, message) in Errors)
            if (line[4..] == code)
                return Fail(result, message);
        return Fail(result, "The board refused the update. Check the board log.");
    }

    /// <summary>Present the one-use enrollment ticket only on the matched maintenance interface.</summary>
    internal static bool Hello(BulkLink link, ReadOnlySpan<byte> ticket, UpdateResult result)
    {
        int length = ticket.IndexOf((byte)0);
        if (length < 0)
            length = ticket.Length;
        ticket = ticket[..length];
        if (length != UpdateAccess.TicketBytes - 1 || !IsLowerHex(ticket))
            return Fail(result, "The board returned an invalid USB update ticket.");
        var request = new byte[6 + length];
        "HELLO "u8.CopyTo(request);
        ticket.CopyTo(request.AsSpan(6));
        bool sent = SendLine(link, request, result);
        CryptographicOperations.ZeroMemory(request);
        if (!sent || !ExpectLine(link, out var reply, BulkFrameMs, result))
            return false;
        return reply == "KVMPANEL-BULK 1 READY" || Fail(result, "USB update protocol version mismatch with the board.");
    }

    internal static bool IsLowerHex(ReadOnlySpan<byte> text)
    {
        foreach (var c in text)
            if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f'))
                return false;
        return true;
    }

    /// <summary>CRC-32/ISO-HDLC for a single block, sent least-significant byte first.</summary>
    internal static uint BlockCrc(ReadOnlySpan<byte> bytes)
    {
        uint crc = uint.MaxValue;
        foreach (var b in bytes)
        {
            crc ^= b;
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
        }
        return crc ^ uint.MaxValue;
    }

    private static string StcVersionText(string value)
    {
        if (value.Length != 4 || !value.All(Uri.IsHexDigit))
            return "—";
        uint version = uint.Parse(value, NumberStyles.HexNumber, CultureInfo.InvariantCulture);
        return I($"{version >> 8}.{version & 0xff}");
    }

    /// <summary>sscanf(line, "STC %31s %4s %4s %1s"): the number of fields converted.</summary>
    private static int ScanStc(string line, string[] fields)
    {
        if (!line.StartsWith("STC", StringComparison.Ordinal))
            return 0;
        int position = 3, count = 0;
        int[] widths = [31, 4, 4, 1];
        foreach (var width in widths)
        {
            while (position < line.Length && char.IsWhiteSpace(line[position]))
                ++position;
            if (position == line.Length)
                break;
            int start = position;
            while (position < line.Length && position - start < width && !char.IsWhiteSpace(line[position]))
                ++position;
            fields[count++] = line[start..position];
        }
        return count;
    }

    /// <summary>Decode the optional post-install STC version comparison from the board.</summary>
    internal static string StcStatus(string line, string current)
    {
        (string State, string Label)[] statuses =
        [
            ("current", "versions match"), ("outdated", "system expects a newer version"),
            ("device_newer", "board firmware is newer"), ("read_failed", "cannot read the board version"),
            ("no_bundled_firmware", "this system provides no STC version"),
            ("invalid_bundle", "STC version info or firmware check failed"),
        ];
        var fields = new string[4];
        if (ScanStc(line, fields) != 3)
            return current;
        foreach (var (state, label) in statuses)
        {
            if (fields[0] != state)
                continue;
            if (fields[1] == "-" && fields[2] == "-")
                return I($"STC · {label}");
            return I($"STC · {label} (system image {StcVersionText(fields[1])}, board {StcVersionText(fields[2])})");
        }
        return current;
    }

    internal static int FrameSize(int length) => (length + 4 + BulkPacket - 1) / BulkPacket * BulkPacket;

    /// <summary>Only a NAK for the current offset allows a complete frame to be sent again.</summary>
    private static bool SendBlock(BulkLink link, byte[] frame, int size, long offset, bool last, UpdateResult result)
    {
        var acknowledgment = I($"ACK {offset + size}");
        var retransmit = I($"NAK {offset}");
        int padded = FrameSize(size);
        uint crc = BlockCrc(frame.AsSpan(0, size));
        for (int i = 0; i < 4; ++i)
            frame[size + i] = (byte)(crc >> (i * 8));
        Array.Clear(frame, size + 4, padded - size - 4);
        for (int attempt = 0; attempt < BulkAttempts; ++attempt)
        {
            result.Uncertain = last;
            if (!PacketIo(link, true, frame.AsSpan(0, padded), BulkFrameMs, result) ||
                !ExpectLine(link, out var reply, BulkFrameMs, result))
                return false;
            if (reply == acknowledgment)
                return true;
            if (reply != retransmit)
                return Fail(result, "The board reported a wrong byte count; sending stopped.");
            result.Uncertain = false;
        }
        return Fail(result, "Three chunk checks failed in a row; sending stopped.");
    }

    /// <summary>Send the package in 256 KiB records and wait for a board-confirmed result.</summary>
    internal static bool Upload(BulkLink link, PackageFile file, byte[] frame, Action<UpdateStage, int> progress,
                                UpdateResult result)
    {
        var request = I($"BEGIN {(file.Type == UpdatePackage.App ? "app" : "system")} {file.Size} {file.Digest}");
        if (!SendLine(link, Encoding.ASCII.GetBytes(request), result) ||
            !ExpectLine(link, out var reply, BulkAppInstallMs, result))
            return false;
        if (reply != "SEND 262144")
            return Fail(result, "Chunk size or update protocol mismatch with the board.");

        progress(UpdateStage.Upload, 0);
        int shown = 0;
        for (long offset = 0; offset < file.Size;)
        {
            int size = (int)Math.Min(file.Size - offset, BulkChunk);
            int count;
            try
            {
                count = file.Read(frame.AsSpan(0, size));
            }
            catch (IOException error)
            {
                return FailWindows(result, "Cannot read the package", error.HResult & 0xffff);
            }
            catch (UnauthorizedAccessException error)
            {
                return FailWindows(result, "Cannot read the package", error.HResult & 0xffff);
            }
            if (count != size)
                return Fail(result, "The package changed size while sending.");
            if (!SendBlock(link, frame, size, offset, offset + size == file.Size, result))
                return false;
            offset += size;
            int percent = (int)(offset * 100 / file.Size);
            if (percent != shown)
            {
                progress(UpdateStage.Upload, percent);
                shown = percent;
            }
        }

        progress(UpdateStage.Verify, 100);
        if (!ExpectLine(link, out reply, BulkAppInstallMs, result))
            return false;
        if (reply != "INSTALLING")
            return Fail(result, "The board did not confirm the package was verified.");
        progress(UpdateStage.Install, 100);
        int installTimeout = file.Type == UpdatePackage.App ? BulkAppInstallMs : BulkSystemInstallMs;
        if (!ExpectLine(link, out reply, installTimeout, result))
            return false;
        if (file.Type == UpdatePackage.App && reply.StartsWith("STC ", StringComparison.Ordinal))
        {
            result.Stc = StcStatus(reply, result.Stc);
            if (!ExpectLine(link, out reply, BulkFrameMs, result))
                return false;
        }
        if (reply != "OK")
            return Fail(result, "The board returned an unknown install result.");
        link.Terminal = true;
        result.Uncertain = false;
        return true;
    }

    private static int Win32Error(Exception error) => error.HResult & 0xffff;

    /// <summary>Hold one read-only file handle through digest and upload to pin the exact input.</summary>
    private static bool OpenPackage(PackageFile file, string path, UpdateResult failure)
    {
        file.Type = Package(path);
        if (file.Type == UpdatePackage.Unknown)
            return Fail(failure, "Choose an app package (.tar) or a system package (.kvs).");
        try
        {
            file.File = File.OpenHandle(path, FileMode.Open, FileAccess.Read, FileShare.Read, FileOptions.SequentialScan);
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or ArgumentException or NotSupportedException)
        {
            return FailWindows(failure, "Cannot open the package", Win32Error(error));
        }
        long size;
        try
        {
            size = RandomAccess.GetLength(file.File);
        }
        catch (IOException error)
        {
            return FailWindows(failure, "Cannot read the package size", Win32Error(error));
        }
        long limit = (file.Type == UpdatePackage.App ? 256L : 1536L) * 1024 * 1024;
        if (size <= 0 || size > limit)
            return Fail(failure, "The package is empty or too large (app 256 MiB, system 1536 MiB).");
        file.Size = size;
        return true;
    }

    /// <summary>Stream the complete file through SHA-256 and rewind it for the upload.</summary>
    internal static bool DigestFile(PackageFile file, WaitHandle cancel, Action<UpdateStage, int> progress,
                                    UpdateResult failure)
    {
        using var hash = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
        var bytes = new byte[64 * 1024];
        progress(UpdateStage.Digest, 0);
        int shown = 0;
        file.Position = 0;
        for (long offset = 0; offset < file.Size;)
        {
            if (Cancelled(cancel))
                return FailCancelled(failure);
            int sizeToRead = (int)Math.Min(bytes.Length, file.Size - offset);
            int count;
            try
            {
                count = file.Read(bytes.AsSpan(0, sizeToRead));
            }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException)
            {
                return FailWindows(failure, "Cannot read the package", Win32Error(error));
            }
            if (count != sizeToRead)
                return Fail(failure, "Cannot compute the SHA-256 of the whole package.");
            hash.AppendData(bytes, 0, count);
            offset += count;
            int percent = (int)(offset * 100 / file.Size);
            if (percent != shown)
            {
                progress(UpdateStage.Digest, percent);
                shown = percent;
            }
        }
        file.Digest = Convert.ToHexStringLower(hash.GetHashAndReset());
        file.Position = 0;
        return true;
    }

    private static bool WaitNormal(IBulkPort port, string location, bool seen, Func<bool> closing)
    {
        long started = Environment.TickCount64;
        while (!closing() && Environment.TickCount64 < started + BulkRestoreMs)
        {
            bool normal = port.NormalPresent(location);
            if (normal && (seen || Environment.TickCount64 >= started + 4000))
                return true;
            if (!normal)
                seen = true;
            Thread.Sleep(200);
        }
        return false;
    }

    /// <summary>Confirm receipt of the final result before the board unbinds maintenance mode.</summary>
    internal static void FinishBulk(BulkLink? link)
    {
        if (link == null || !link.Terminal)
            return;
        var close = new byte[BulkPacket];
        "CLOSE\n"u8.CopyTo(close);
        link.Transfer.Transfer(true, close, out _, 1000);
    }

    /// <summary>Validate, authorize, transfer and follow the normal USB profile restoration.</summary>
    public static bool UpdateFile(string path, WaitHandle cancel, Func<UpdateAccess, UpdateResult, bool> authorize,
                                  Action<UpdateStage, int> progress, Func<bool> closing, IBulkPort port,
                                  UpdateResult result)
    {
        using var file = new PackageFile();
        using var access = new UpdateAccess();
        IBulkTransfer? usb = null;
        BulkLink? link = null;
        bool seen = false, complete = false;
        var frame = new byte[FrameSize(BulkChunk)];
        try
        {
            if (OpenPackage(file, path, result) && DigestFile(file, cancel, progress, result))
            {
                progress(UpdateStage.Authorize, 0);
                if (authorize(access, result))
                {
                    progress(UpdateStage.Connect, 0);
                    usb = port.Open(access.Location, cancel, ref seen, result);
                    if (usb != null)
                    {
                        link = new BulkLink(usb, cancel);
                        if (Hello(link, access.Ticket, result))
                        {
                            CryptographicOperations.ZeroMemory(access.Ticket);
                            complete = Upload(link, file, frame, progress, result);
                        }
                    }
                }
            }
        }
        finally
        {
            CryptographicOperations.ZeroMemory(access.Ticket);
            FinishBulk(link);
            usb?.Dispose();
            file.Dispose();
            CryptographicOperations.ZeroMemory(frame);
        }
        if (access.MaySwitch)
        {
            progress(UpdateStage.Restore, complete ? 100 : 0);
            result.RestorePending = !WaitNormal(port, access.Location, seen, closing);
        }
        return complete;
    }
}
