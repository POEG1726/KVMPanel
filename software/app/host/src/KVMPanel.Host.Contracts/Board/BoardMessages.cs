// Board replies and their Chinese status lines; port of companion_ui_receive and the USB summary in read_settings
// (pc-telemetry companion_ui.c).

using System.Text.Json.Nodes;

namespace KVMPanel.Host.Contracts.Board;

/// <summary>What an error reply does to the login state.</summary>
public enum BoardErrorKind
{
    /// <summary>First login: the factory password must be changed before anything else.</summary>
    PasswordChange,
    /// <summary>The session is gone; the form is cleared and the login card shown again.</summary>
    SignedOut,
    /// <summary>No board with two-way HID.</summary>
    Disconnected,
    Other,
}

public static class BoardMessages
{
    public const string Intro = "通过 USB 登录板端账号以读取设置。";
    public const string Busy = "正在通过 USB 与 KVMPanel 通讯…";
    public const string Saved = "已保存到 KVMPanel。";
    public const string Reconnected = "KVMPanel 已重连。";
    public const string Read = "已读取 KVMPanel 配置。";
    public const string Incomplete = "KVMPanel 返回的配置不完整。";
    public const string NeedLogin = "请输入板端用户名和密码。";
    public const string NeedPasswords = "请输入原密码和新密码。";
    public const string Reenumerating = "正在重新枚举，等待 KVMPanel 重连…";

    /// <summary>The status line and state change for a board error string (null when the reply had none).</summary>
    public static (BoardErrorKind Kind, string Message) ForError(string? error) => error switch
    {
        "password_change_required" => (BoardErrorKind.PasswordChange, "首次登录需修改出厂密码。请输入原密码和下方的新密码。"),
        "unauthenticated" or "unauthorized" or "auth_required" or "session_expired" => (BoardErrorKind.SignedOut, "请重新登录 KVMPanel。"),
        "usb_disconnected" => (BoardErrorKind.Disconnected, "未连接到支持双向 HID 的 KVMPanel。"),
        // The old window showed the error string itself when it fit its 120-character buffer.
        { Length: > 0 and < 120 } => (BoardErrorKind.Other, error),
        _ => (BoardErrorKind.Other, "USB 请求未完成，请刷新后重试。"),
    };

    /// <summary>The USB card's summary: applied vs requested, endpoint budget and the functions now enabled.</summary>
    public static string UsbSummary(JsonNode? data)
    {
        var config = BoardJson.Item(data, "config");
        var usb = BoardJson.Item(config, "usb");
        var applied = BoardJson.Item(data, "applied_usb");
        var enabled = "当前启用：";
        foreach (var (key, name) in BoardChoices.UsbOptions)
            if (BoardJson.IsTrue(BoardJson.Item(applied, key))) enabled += " " + name;
        var state = !BoardJson.IsObject(applied) ? "USB 生效状态未知。"
            : BoardJson.Equal(usb, applied) ? "USB 设置已生效。"
            : "USB 设置待应用。应用后 USB 会重新枚举。";
        var budget = BoardJson.Item(data, "budget");
        return BoardJson.IsObject(budget)
            ? $"{state}  IN {BoardJson.Int(BoardJson.Item(budget, "in"))}/5，OUT {BoardJson.Int(BoardJson.Item(budget, "out"))}/5\n{enabled}"
            : $"{state}\n{enabled}";
    }

    /// <summary>read_settings refuses a config without these sections.</summary>
    public static bool Complete(JsonNode? config) =>
        BoardJson.IsObject(BoardJson.Item(config, "panel")) && BoardJson.IsObject(BoardJson.Item(config, "usb")) &&
        BoardJson.IsObject(BoardJson.Item(config, "function_key"));
}

/// <summary>A board JSON-RPC reply: {"ok":true,"data":...} or {"ok":false,"error":"..."}.</summary>
public sealed record BoardReply(bool Ok, string? Error, JsonNode? Data)
{
    public static BoardReply Parse(JsonNode? reply) =>
        new(BoardJson.IsTrue(BoardJson.Item(reply, "ok")), BoardJson.String(BoardJson.Item(reply, "error")), BoardJson.Item(reply, "data"));

    public static BoardReply Failure(string error) => new(false, error, null);
}
