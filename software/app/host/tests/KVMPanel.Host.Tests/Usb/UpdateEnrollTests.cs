using System.Text;
using System.Text.Json.Nodes;
using KVMPanel.Host.Core.Usb;

namespace KVMPanel.Host.Tests.Usb;

/// <summary>Port of companion_update_test in companion_ui.c: two HID exchanges, safe media refusal, first login.</summary>
public class UpdateEnrollTests
{
    private sealed class Fixture(bool firstLogin = false, string? error = null)
    {
        public int Requests { get; private set; }
        public List<string> Wire { get; } = [];

        public UsbResult Exchange(byte[] message, out JsonNode? answer, WaitHandle cancel)
        {
            answer = null;
            var text = Encoding.UTF8.GetString(message);
            Wire.Add(text);
            var request = JsonNode.Parse(text);
            var name = CJson.StringItem(request, "method");
            if (Requests++ == 0)
            {
                if (name != "auth.login" || CJson.StringItem(request, "username") != "tester" ||
                    CJson.StringItem(request, "password") != "sample-password")
                    return UsbResult.Interrupted;
                answer = JsonNode.Parse(firstLogin
                    ? "{\"ok\":true,\"data\":{\"token\":\"test-session\",\"must_change_password\":true}}"
                    : "{\"ok\":true,\"data\":{\"token\":\"test-session\",\"must_change_password\":false}}");
            }
            else
            {
                if (name != "update.bulk" || CJson.StringItem(request, "token") != "test-session")
                    return UsbResult.Interrupted;
                answer = error != null
                    ? BoardSession.ErrorReply(error)
                    : JsonNode.Parse("{\"ok\":true,\"data\":{\"accepted\":true,\"ticket\":\"0123456789abcdef0123456789abcdef\"}}");
            }
            return answer != null ? UsbResult.Ok : UsbResult.Interrupted;
        }
    }

    private static byte[] Password()
    {
        var password = new byte[UsbUpdate.PasswordChars * 4 + 1];
        "sample-password"u8.CopyTo(password);
        return password;
    }

    [Fact]
    public void EnrollmentFixtures()
    {
        using var cancel = new ManualResetEvent(false);
        Fixture[] cases = [new(), new(error: "in_use"), new(firstLogin: true)];
        for (int i = 0; i < cases.Length; ++i)
        {
            var fixture = cases[i];
            using var access = new UpdateAccess();
            var result = new UpdateResult();
            var password = Password();
            var state = UpdateEnroll.Enroll(fixture.Exchange, "tester", password, cancel, access, result);
            Assert.Equal(UsbResult.Ok, state);
            Assert.All(password, b => Assert.Equal(0, b));
            Assert.Equal(i == 2 ? 1 : 2, fixture.Requests);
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
                Assert.Contains(i == 1 ? "安全弹出" : "出厂密码", result.Message);
            }
        }
        Assert.Equal("{\"method\":\"auth.login\",\"username\":\"tester\",\"password\":\"sample-password\"}", cases[0].Wire[0]);
        Assert.Equal("{\"method\":\"update.bulk\",\"token\":\"test-session\"}", cases[0].Wire[1]);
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
        }, "tester", Password(), cancel, access, result);
        Assert.Equal("已取消 USB 升级。", result.Message);
    }

    [Fact]
    public void LoginErrorsAreExplained()
    {
        using var cancel = new ManualResetEvent(false);
        using var access = new UpdateAccess();
        var result = new UpdateResult();
        UpdateEnroll.Enroll((byte[] _, out JsonNode? answer, WaitHandle _) =>
        {
            answer = JsonNode.Parse("{\"ok\":false,\"error\":\"invalid_credentials\"}");
            return UsbResult.Ok;
        }, "tester", Password(), cancel, access, result);
        Assert.Equal("KVMPanel 用户名或密码错误。", result.Message);
        Assert.False(access.MaySwitch);
    }
}
