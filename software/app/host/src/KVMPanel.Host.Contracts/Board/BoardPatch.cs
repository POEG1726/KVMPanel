// Board config form → config.patch; port of remove_equal, read_pages and settings_patch in pc-telemetry companion_ui.c.

using System.Text.Json.Nodes;

namespace KVMPanel.Host.Contracts.Board;

/// <summary>
/// The settings form as the operator left it. Combo choices are indexes into <see cref="BoardChoices"/>; a value the
/// form could not read (an empty number box) is null.
/// </summary>
public sealed record BoardForm(
    int? Brightness, int? SleepMinutes, int Orientation, int Language,
    IReadOnlyList<string> Pages, int StartPage, string Thresholds, string HiddenMetrics,
    int ChordTap, int ChordHold, int NetMode, IReadOnlyList<bool> Usb, bool RemoteKvm, MicSettings Mic);

public static class BoardPatch
{
    public const string RangeError = "Brightness is 0–100% and screen-off time 0–120 minutes.";
    public const string FormError = "Check the page order, the start page, the thresholds object and the hidden metrics array.";
    public const string Unchanged = "No settings changed.";

    /// <summary>Transfer only edited configuration values so other clients' changes survive a save.</summary>
    public static void RemoveEqual(JsonObject patch, JsonNode? before)
    {
        var old = before as JsonObject;
        foreach (var key in patch.Select(p => p.Key).ToList())
        {
            var item = patch[key];
            JsonNode? previous = null;
            var present = old is not null && old.TryGetPropertyValue(key, out previous);
            if (item is JsonObject inner && previous is JsonObject innerBefore)
                RemoveEqual(inner, innerBefore);
            if ((item is JsonObject { Count: 0 }) || (present && BoardJson.Equal(item, previous)))
                patch.Remove(key);
        }
    }

    /// <summary>
    /// The page order as a JSON array: only known pages, each once, home among them and the start page shown.
    /// Null when invalid. Words are split as strtok(", \t") did on the old text field.
    /// </summary>
    public static JsonArray? ReadPages(string text, int startPage) =>
        ReadPages(text.Split([',', ' ', '\t'], StringSplitOptions.RemoveEmptyEntries), startPage);

    public static JsonArray? ReadPages(IEnumerable<string> words, int startPage)
    {
        var list = new JsonArray();
        var mask = 0u;
        foreach (var word in words)
        {
            var i = BoardChoices.IndexOf(BoardChoices.Pages, word);
            if (i < 0 || (mask & (1u << i)) != 0) return null;
            list.Add((JsonNode?)JsonValue.Create(word));
            mask |= 1u << i;
        }
        if ((mask & 1u) == 0 || startPage < 0 || startPage >= BoardChoices.Pages.Length || (mask & (1u << startPage)) == 0)
            return null;
        return list;
    }

    /// <summary>
    /// Convert the form to validated config.patch params {"patch":{...}} holding only changed fields, or an error
    /// for the status line. <paramref name="current"/> is the config last read from the board.
    /// </summary>
    public static (JsonObject? Params, string? Error) Build(BoardForm form, JsonNode? current, MicSettings micBefore)
    {
        if (form.SleepMinutes is not { } sleep || sleep < 0 || sleep > 120 || form.Brightness is not { } light || light < 0 || light > 100)
            return (null, RangeError);
        var ordered = ReadPages(form.Pages, form.StartPage);
        var thresholds = BoardJson.Parse(form.Thresholds) as JsonObject;
        var hidden = BoardJson.Parse(form.HiddenMetrics) as JsonArray;
        if (ordered is null || thresholds is null || hidden is null)
            return (null, FormError);
        if (BoardJson.Item(BoardJson.Item(current, "panel"), "thresholds") is JsonObject oldThresholds)
            foreach (var (key, _) in oldThresholds)
                if (!thresholds.ContainsKey(key))
                    thresholds[key] = null;     // a deleted threshold is sent as null

        var panel = new JsonObject
        {
            ["brightness"] = light,
            ["offline_sleep_min"] = sleep,
            ["orientation"] = BoardChoices.At(BoardChoices.Orientations, form.Orientation),
            ["language"] = BoardChoices.At(BoardChoices.Languages, form.Language),
            ["pages"] = ordered,
            ["start_page"] = BoardChoices.At(BoardChoices.Pages, form.StartPage),
            ["thresholds"] = thresholds,
            ["hidden_metrics"] = hidden,
        };
        var keys = new JsonObject
        {
            ["chord_tap"] = BoardChoices.At(BoardChoices.Actions, form.ChordTap),
            ["chord_hold"] = BoardChoices.At(BoardChoices.Actions, form.ChordHold),
        };
        var usb = new JsonObject { ["net_mode"] = BoardChoices.At(BoardChoices.NetModes, form.NetMode) };
        for (var i = 0; i < BoardChoices.UsbOptions.Length; ++i)
            usb[BoardChoices.UsbOptions[i].Key] = i < form.Usb.Count && form.Usb[i];
        var patch = new JsonObject
        {
            ["panel"] = panel,
            ["keys"] = keys,
            ["usb"] = usb,
            ["kvm"] = new JsonObject { ["enabled"] = form.RemoteKvm },
        };
        if (MicSettings.Patch(micBefore, form.Mic) is { } microphone)
            patch["microphone"] = microphone;
        RemoveEqual(patch, current);
        if (patch.Count == 0)
            return (null, Unchanged);
        return (new JsonObject { ["patch"] = patch }, null);
    }
}
