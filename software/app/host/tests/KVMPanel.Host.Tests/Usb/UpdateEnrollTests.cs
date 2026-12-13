using System.Text;
using System.Text.Json.Nodes;
using KVMPanel.Host.Core.Usb;

namespace KVMPanel.Host.Tests.Usb;

/// <summary>Port of companion_update_test in companion_ui.c: one HID exchange without a login, safe media refusal.</summary>
public class UpdateEnrollTests
{
    private sealed class Fixture(string? error = null)
    {
        public int Requests { get; private set; }
        public List<string> Wire { get; } = [];

        public UsbResult Exchange(byte[] message, out JsonNode? answer, WaitHandle cancel)
        {
            answer = null;
            var text = Encoding.UTF8.GetString(message);
            Wire.Add(text);
            ++Requests;
            var request = JsonNode.Parse(text);
            if (CJson.StringItem(request, "method") != "update.bulk")
                return UsbResult.Interrupted;
            answer = error != null
                ? BoardSession.ErrorReply(error)
                : JsonNode.Parse("{\"ok\":true,\"data\":{\"accepted\":true,\"ticket\":\"0123456789abcdef0123456789abcdef\"}}");
            return UsbResult.Ok;
        }
    }

    [Fact]
    public void EnrollmentFixtures()
    {
        using var cancel = new ManualResetEvent(false);
        Fixture[] cases = [new(), new(error: "in_use"), new(error: "busy")];
        for (int i = 0; i < cases.Length; ++i)
        {
            var fixture = cases[i];
            using var access = new UpdateAccess();
            var result = new UpdateResult();
            var state = UpdateEnroll.Enroll(fixture.Exchange, cancel, access, result);
            Assert.Equal(UsbResult.Ok, state);
            Assert.Equal(1, fixture.Requests);
            Assert.Equal(i == 0, access.MaySwitch);
            var ticket = Encoding.ASCII.GetString(access.Ticket).TrimEnd('\0');
            if (i == 0)
            {
                Assert.Equal("0123456789abcdef0123456789abcdef", ticket);
                Assert.Equal("", result.Message);
            }
            else
            {
                Assert.Equal("", ticket);
                Assert.Contains(i == 1 ? "Eject it safely" : "busy with another update", result.Message);
            }
        }
        // No account, password or token goes over USB.
        Assert.Equal("{\"method\":\"update.bulk\"}", cases[0].Wire[0]);
    }

    [Fact]
    public void CancelledEnrollmentReportsCancel()
    {
        using var cancel = new ManualResetEvent(true);
        using var access = new UpdateAccess();
        var result = new UpdateResult();
        UpdateEnroll.Enroll((byte[] _, out JsonNode? answer, WaitHandle _) =>
        {
            answer = null;
            return UsbResult.Interrupted;
        }, cancel, access, result);
        Assert.Equal("USB update cancelled.", result.Message);
    }

    [Fact]
    public void InvalidTicketIsRefused()
    {
        using var cancel = new ManualResetEvent(false);
        using var access = new UpdateAccess();
        var result = new UpdateResult();
        UpdateEnroll.Enroll((byte[] _, out JsonNode? answer, WaitHandle _) =>
        {
            answer = JsonNode.Parse("{\"ok\":true,\"data\":{\"accepted\":true,\"ticket\":\"NOT-HEX\"}}");
            return UsbResult.Ok;
        }, cancel, access, result);
        Assert.Equal("The board returned an invalid USB update ticket.", result.Message);
        Assert.False(access.HasTicket);
    }

    [Fact]
    public void OldBoardsAreExplained()
    {
        using var cancel = new ManualResetEvent(false);
        using var access = new UpdateAccess();
        var result = new UpdateResult();
        UpdateEnroll.Enroll((byte[] _, out JsonNode? answer, WaitHandle _) =>
        {
            answer = JsonNode.Parse("{\"ok\":false,\"error\":\"unknown_method\"}");
            return UsbResult.Ok;
        }, cancel, access, result);
        Assert.Equal("The board software does not support WinUSB update mode.", result.Message);
        Assert.False(access.MaySwitch);
    }
}
