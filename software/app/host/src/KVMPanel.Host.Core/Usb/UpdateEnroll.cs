// Port of update_enroll in pc-telemetry companion_ui.c: request WinUSB mode over HID. The board trusts its USB host,
// so no account login comes first; the one-time ticket still guards the WinUSB device.

using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;

namespace KVMPanel.Host.Core.Usb;

/// <summary>One HID exchange: request bytes (cleared by the callee) to a parsed reply.</summary>
internal delegate UsbResult UpdateExchange(byte[] request, out JsonNode? answer, WaitHandle cancel);

internal static class UpdateEnroll
{
    private static string RequestError(JsonNode? answer) => CJson.StringItem(answer, "error") switch
    {
        "in_use" or "share_busy" => "Virtual media or the shared drive is still in use. Eject it safely on this PC, take the media back on KVMPanel, then try again.",
        "busy" => "KVMPanel is busy with another update or USB switch.",
        "unknown_method" => "The board software does not support WinUSB update mode.",
        null => "No reply from KVMPanel over HID. Check the connection.",
        _ => "KVMPanel did not confirm the switch to USB update mode.",
    };

    private static bool Successful(JsonNode? answer) => CJson.IsTrue(answer, "ok");

    /// <summary>Ask the board for update mode and hand off only the ticket.</summary>
    public static UsbResult Enroll(UpdateExchange rpc, WaitHandle cancel, UpdateAccess access, UpdateResult result)
    {
        access.MaySwitch = true;
        var state = rpc("{\"method\":\"update.bulk\"}"u8.ToArray(), out var answer, cancel);
        string? detail = RequestError(answer);
        if (state == UsbResult.Ok && answer != null && !Successful(answer))
            access.MaySwitch = false;
        if (state == UsbResult.Ok && Successful(answer))
        {
            var data = CJson.Item(answer, "data");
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
                detail = "The board returned an invalid USB update ticket.";
        }
        if (cancel.WaitOne(0) && !access.HasTicket)
            detail = "USB update cancelled.";
        if (detail != null)
            result.Message = detail;
        return state;
    }
}
