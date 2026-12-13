using System.Text.Json.Nodes;
using KVMPanel.Host.Contracts.Board;

namespace KVMPanel.Host.Tests.Board;

/// <summary>companion_ui_receive's error lines and read_settings' USB summary.</summary>
public class BoardMessagesTests
{
    private const string Old = "This board still asks for a login over USB. Update the KVMPanel software, for example from the web UI.";

    [Theory]
    [InlineData("password_change_required", BoardErrorKind.Other, Old)]
    [InlineData("unauthenticated", BoardErrorKind.Other, Old)]
    [InlineData("unauthorized", BoardErrorKind.Other, Old)]
    [InlineData("auth_required", BoardErrorKind.Other, Old)]
    [InlineData("session_expired", BoardErrorKind.Other, Old)]
    [InlineData("usb_disconnected", BoardErrorKind.Disconnected, "No KVMPanel with two-way HID connected.")]
    [InlineData("usb_timeout", BoardErrorKind.Other, "usb_timeout")]
    [InlineData("usb_companion_required", BoardErrorKind.Other, "usb_companion_required")]
    [InlineData(null, BoardErrorKind.Other, "The USB request did not finish. Refresh and try again.")]
    [InlineData("", BoardErrorKind.Other, "The USB request did not finish. Refresh and try again.")]
    public void ErrorLines(string? error, BoardErrorKind kind, string message) =>
        Assert.Equal((kind, message), BoardMessages.ForError(error));

    [Fact]
    public void OverlongErrorFallsBack()
    {
        Assert.Equal(new string('x', 119), BoardMessages.ForError(new string('x', 119)).Message);
        Assert.Equal("The USB request did not finish. Refresh and try again.", BoardMessages.ForError(new string('x', 120)).Message);
    }

    [Fact]
    public void UsbSummaryShowsStateBudgetAndAppliedFunctions()
    {
        var pending = JsonNode.Parse("{\"config\":{\"usb\":{\"net_mode\":\"ncm\",\"keyboard\":true,\"acm\":true}}," +
                                     "\"applied_usb\":{\"net_mode\":\"ncm\",\"keyboard\":true,\"acm\":false},\"budget\":{\"in\":4,\"out\":3}}");
        Assert.Equal("USB settings are pending. Applying them re-enumerates USB.  IN 4/5, OUT 3/5\nEnabled now: Keyboard", BoardMessages.UsbSummary(pending));
        var applied = JsonNode.Parse("{\"config\":{\"usb\":{\"keyboard\":true,\"storage\":true}},\"applied_usb\":{\"storage\":true,\"keyboard\":true}}");
        Assert.Equal("USB settings are in effect.\nEnabled now: Keyboard, Virtual media", BoardMessages.UsbSummary(applied));
        Assert.Equal("USB state unknown.\nEnabled now: none", BoardMessages.UsbSummary(JsonNode.Parse("{\"config\":{\"usb\":{}}}")));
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
