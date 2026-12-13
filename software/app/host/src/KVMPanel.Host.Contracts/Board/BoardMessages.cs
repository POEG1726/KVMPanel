// Board replies and their status lines; port of companion_ui_receive and the USB summary in read_settings
// (pc-telemetry companion_ui.c). The board trusts its USB host, so there is no login state.

using System.Text.Json.Nodes;

namespace KVMPanel.Host.Contracts.Board;

/// <summary>What an error reply means for the page.</summary>
public enum BoardErrorKind
{
    /// <summary>No board with two-way HID.</summary>
    Disconnected,
    Other,
}

public static class BoardMessages
{
    public const string Intro = "Board settings are read over USB.";
    public const string Busy = "Talking to KVMPanel over USB…";
    public const string Saved = "Saved to KVMPanel.";
    public const string Reconnected = "KVMPanel reconnected.";
    public const string Read = "KVMPanel settings read.";
    public const string Incomplete = "KVMPanel returned incomplete settings.";
    public const string Reenumerating = "USB is re-enumerating. Waiting for KVMPanel to reconnect…";
    /// <summary>An old kvmd still asks for an account over USB.</summary>
    public const string OldBoard = "This board still asks for a login over USB. Update the KVMPanel software, for example from the web UI.";

    /// <summary>The status line and state change for a board error string (null when the reply had none).</summary>
    public static (BoardErrorKind Kind, string Message) ForError(string? error) => error switch
    {
        "password_change_required" or "unauthenticated" or "unauthorized" or "auth_required" or "session_expired"
            => (BoardErrorKind.Other, OldBoard),
        "usb_disconnected" => (BoardErrorKind.Disconnected, "No KVMPanel with two-way HID connected."),
        // The old window showed the error string itself when it fit its 120-character buffer.
        { Length: > 0 and < 120 } => (BoardErrorKind.Other, error),
        _ => (BoardErrorKind.Other, "The USB request did not finish. Refresh and try again."),
    };

    /// <summary>The USB card's summary: applied vs requested, endpoint budget and the functions now enabled.</summary>
    public static string UsbSummary(JsonNode? data)
    {
        var config = BoardJson.Item(data, "config");
        var usb = BoardJson.Item(config, "usb");
        var applied = BoardJson.Item(data, "applied_usb");
        var names = BoardChoices.UsbOptions.Where(o => BoardJson.IsTrue(BoardJson.Item(applied, o.Key))).Select(o => o.Name);
        var enabled = "Enabled now: " + (names.Any() ? string.Join(", ", names) : "none");
        var state = !BoardJson.IsObject(applied) ? "USB state unknown."
            : BoardJson.Equal(usb, applied) ? "USB settings are in effect."
            : "USB settings are pending. Applying them re-enumerates USB.";
        var budget = BoardJson.Item(data, "budget");
        return BoardJson.IsObject(budget)
            ? $"{state}  IN {BoardJson.Int(BoardJson.Item(budget, "in"))}/5, OUT {BoardJson.Int(BoardJson.Item(budget, "out"))}/5\n{enabled}"
            : $"{state}\n{enabled}";
    }

    /// <summary>read_settings refuses a config without these sections.</summary>
    public static bool Complete(JsonNode? config) =>
        BoardJson.IsObject(BoardJson.Item(config, "panel")) && BoardJson.IsObject(BoardJson.Item(config, "usb")) &&
        BoardJson.IsObject(BoardJson.Item(config, "keys"));
}

/// <summary>A board JSON-RPC reply: {"ok":true,"data":...} or {"ok":false,"error":"..."}.</summary>
public sealed record BoardReply(bool Ok, string? Error, JsonNode? Data)
{
    public static BoardReply Parse(JsonNode? reply) =>
        new(BoardJson.IsTrue(BoardJson.Item(reply, "ok")), BoardJson.String(BoardJson.Item(reply, "error")), BoardJson.Item(reply, "data"));

    public static BoardReply Failure(string error) => new(false, error, null);
}
