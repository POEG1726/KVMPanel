using System.Text.Json.Nodes;
using KVMPanel.Host.Contracts.Board;

namespace KVMPanel.Host.Tests.Board;

/// <summary>companion_ui_receive's error lines and read_settings' USB summary.</summary>
public class BoardMessagesTests
{
    [Theory]
    [InlineData("password_change_required", BoardErrorKind.PasswordChange, "首次登录需修改出厂密码。请输入原密码和下方的新密码。")]
    [InlineData("unauthenticated", BoardErrorKind.SignedOut, "请重新登录 KVMPanel。")]
    [InlineData("unauthorized", BoardErrorKind.SignedOut, "请重新登录 KVMPanel。")]
    [InlineData("auth_required", BoardErrorKind.SignedOut, "请重新登录 KVMPanel。")]
    [InlineData("session_expired", BoardErrorKind.SignedOut, "请重新登录 KVMPanel。")]
    [InlineData("usb_disconnected", BoardErrorKind.Disconnected, "未连接到支持双向 HID 的 KVMPanel。")]
    [InlineData("usb_timeout", BoardErrorKind.Other, "usb_timeout")]
    [InlineData("invalid_credentials", BoardErrorKind.Other, "invalid_credentials")]
    [InlineData(null, BoardErrorKind.Other, "USB 请求未完成，请刷新后重试。")]
    [InlineData("", BoardErrorKind.Other, "USB 请求未完成，请刷新后重试。")]
    public void ErrorLines(string? error, BoardErrorKind kind, string message) =>
        Assert.Equal((kind, message), BoardMessages.ForError(error));

    [Fact]
    public void OverlongErrorFallsBack()
    {
        Assert.Equal(new string('x', 119), BoardMessages.ForError(new string('x', 119)).Message);
        Assert.Equal("USB 请求未完成，请刷新后重试。", BoardMessages.ForError(new string('x', 120)).Message);
    }

    [Fact]
    public void UsbSummaryShowsStateBudgetAndAppliedFunctions()
    {
        var pending = JsonNode.Parse("{\"config\":{\"usb\":{\"net_mode\":\"ncm\",\"keyboard\":true,\"acm\":true}}," +
                                     "\"applied_usb\":{\"net_mode\":\"ncm\",\"keyboard\":true,\"acm\":false},\"budget\":{\"in\":4,\"out\":3}}");
        Assert.Equal("USB 设置待应用。应用后 USB 会重新枚举。  IN 4/5，OUT 3/5\n当前启用： 键盘", BoardMessages.UsbSummary(pending));
        var applied = JsonNode.Parse("{\"config\":{\"usb\":{\"keyboard\":true,\"storage\":true}},\"applied_usb\":{\"storage\":true,\"keyboard\":true}}");
        Assert.Equal("USB 设置已生效。\n当前启用： 键盘 虚拟介质", BoardMessages.UsbSummary(applied));
        Assert.Equal("USB 生效状态未知。\n当前启用：", BoardMessages.UsbSummary(JsonNode.Parse("{\"config\":{\"usb\":{}}}")));
    }

    [Fact]
    public void ReplyParsing()
    {
        Assert.Equal(new BoardReply(false, "busy", null), BoardReply.Parse(JsonNode.Parse("{\"ok\":false,\"error\":\"busy\"}")));
        var ok = BoardReply.Parse(JsonNode.Parse("{\"ok\":true,\"data\":{\"config\":{}}}"));
        Assert.True(ok.Ok);
        Assert.NotNull(ok.Data);
        Assert.False(BoardReply.Parse(null).Ok);
    }

    [Fact]
    public void CompleteNeedsPanelUsbAndKeys()
    {
        Assert.True(BoardMessages.Complete(JsonNode.Parse("{\"panel\":{},\"usb\":{},\"keys\":{}}")));
        Assert.False(BoardMessages.Complete(JsonNode.Parse("{\"panel\":{},\"usb\":{}}")));
        Assert.False(BoardMessages.Complete(JsonNode.Parse("{\"panel\":{},\"usb\":{},\"function_key\":{}}")));
    }
}
