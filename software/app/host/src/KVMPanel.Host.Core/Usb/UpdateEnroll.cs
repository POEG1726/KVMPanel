// Port of update_enroll in pc-telemetry companion_ui.c: authenticate over HID and request WinUSB mode.

using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;

namespace KVMPanel.Host.Core.Usb;

/// <summary>One HID exchange: request bytes (cleared by the callee) to a parsed reply.</summary>
internal delegate UsbResult UpdateExchange(byte[] request, out JsonNode? answer, WaitHandle cancel);

internal static class UpdateEnroll
{
    private static string LoginError(JsonNode? answer) => CJson.StringItem(answer, "error") switch
    {
        "invalid_credentials" => "KVMPanel 用户名或密码错误。",
        "rate_limited" or "locked" => "KVMPanel 暂时限制登录，请稍后重试。",
        _ => "无法通过 HID 登录 KVMPanel，请检查连接。",
    };

    private static string RequestError(JsonNode? answer) => CJson.StringItem(answer, "error") switch
    {
        "in_use" or "share_busy" => "虚拟介质或共享盘仍在使用。请先在电脑上安全弹出，再从 KVMPanel 收回介质后重试。",
        "forbidden" or "unauthenticated" => "当前 KVMPanel 账号没有更新权限，或需要重新登录。",
        "busy" => "KVMPanel 正在处理另一项升级或 USB 切换。",
        "unknown_method" => "当前板端软件不支持 WinUSB 升级模式。",
        _ => "KVMPanel 未确认切换至 USB 升级模式。",
    };

    private static bool Successful(JsonNode? answer) => CJson.IsTrue(answer, "ok");

    private static byte[] Request(string method, params (string Key, ReadOnlyMemory<byte> Value)[] fields)
    {
        using var writer = new CJsonWriter();
        writer.Raw("{\"method\":");
        writer.String(method);
        foreach (var (key, value) in fields)
        {
            writer.Raw((byte)',');
            writer.String(key);
            writer.Raw((byte)':');
            writer.String(value.Span);
        }
        writer.Raw((byte)'}');
        return writer.ToArray();
    }

    /// <summary>Keep the HID account token independent of the settings and hand off only the ticket.
    /// The password buffer is cleared once the request is built.</summary>
    public static UsbResult Enroll(UpdateExchange rpc, string username, byte[] password, WaitHandle cancel,
                                   UpdateAccess access, UpdateResult result)
    {
        int passwordLength = Array.IndexOf(password, (byte)0);
        if (passwordLength < 0)
            passwordLength = password.Length;
        var message = Request("auth.login", ("username", Encoding.UTF8.GetBytes(username)),
                              ("password", password.AsMemory(0, passwordLength)));
        CryptographicOperations.ZeroMemory(password);
        var state = rpc(message, out var answer, cancel);
        string? detail = LoginError(answer);
        if (state == UsbResult.Ok && Successful(answer))
        {
            var data = CJson.Item(answer, "data");
            var session = CJson.StringItem(data, "token");
            bool firstLogin = CJson.IsTrue(data, "must_change_password");
            if (string.IsNullOrEmpty(session) || firstLogin)
            {
                detail = firstLogin ? "请先在 KVMPanel USB 设置或网页中修改出厂密码。" : "KVMPanel 未返回有效的 HID 登录会话。";
            }
            else
            {
                var token = Encoding.UTF8.GetBytes(session);
                message = Request("update.bulk", ("token", token));
                CryptographicOperations.ZeroMemory(token);
                access.MaySwitch = true;
                state = rpc(message, out answer, cancel);
                detail = RequestError(answer);
                if (state == UsbResult.Ok && answer != null && !Successful(answer))
                    access.MaySwitch = false;
                if (state == UsbResult.Ok && Successful(answer))
                {
                    data = CJson.Item(answer, "data");
                    var ticket = CJson.StringItem(data, "ticket");
                    if (ticket != null)
                    {
                        var bytes = Encoding.UTF8.GetBytes(ticket);
                        if (CJson.IsTrue(data, "accepted") && bytes.Length == UpdateAccess.TicketBytes - 1 &&
                            UsbUpdate.IsLowerHex(bytes))
                        {
                            bytes.CopyTo(access.Ticket, 0);
                            access.Ticket[^1] = 0;
                            detail = null;
                        }
                        CryptographicOperations.ZeroMemory(bytes);
                    }
                    if (detail != null)
                        detail = "板端返回了无效的 USB 升级凭证。";
                }
            }
        }
        if (cancel.WaitOne(0) && !access.HasTicket)
            detail = "已取消 USB 升级。";
        if (detail != null)
            result.Message = detail;
        return state;
    }
}
