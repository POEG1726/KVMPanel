// Microphone array settings; port of mic_settings_read, mic_settings_patch and audio_controls_enabled in
// pc-telemetry companion_ui.c.

using System.Text.Json.Nodes;

namespace KVMPanel.Host.Contracts.Board;

/// <summary>Microphone array settings shared by the settings page and the board configuration.</summary>
public readonly record struct MicSettings(bool Directional, bool DenoiseAuto, int Strength, bool Key3Ref, bool Gtcrn)
{
    public const int DefaultStrength = 40;
    public const int StrengthStep = 5;

    /// <summary>Board defaults when the config has no microphone section.</summary>
    public static readonly MicSettings Defaults = new(true, true, DefaultStrength, false, false);

    public static int ClampPercent(int value) => value < 0 ? 0 : value > 100 ? 100 : value;

    /// <summary>The slider snaps to multiples of 5, as the old trackbar handler did.</summary>
    public static int Snap(int position) => ClampPercent((position + StrengthStep / 2) / StrengthStep * StrengthStep);

    /// <summary>Take the "microphone" section from a board config object, keeping board defaults when absent.</summary>
    public static MicSettings Read(JsonNode? config)
    {
        var result = Defaults;
        var mic = BoardJson.Item(config, "microphone");
        if (!BoardJson.IsObject(mic)) return result;
        var flag = BoardJson.Item(mic, "directional");
        if (BoardJson.IsBool(flag)) result = result with { Directional = BoardJson.IsTrue(flag) };
        flag = BoardJson.Item(mic, "denoise_auto");
        if (BoardJson.IsBool(flag)) result = result with { DenoiseAuto = BoardJson.IsTrue(flag) };
        var strength = BoardJson.Item(mic, "denoise_strength");
        if (BoardJson.IsNumber(strength)) result = result with { Strength = ClampPercent(BoardJson.Int(strength)) };
        var layout = BoardJson.String(BoardJson.Item(mic, "layout"));
        var postfilter = BoardJson.String(BoardJson.Item(mic, "postfilter"));
        return result with { Key3Ref = layout == BoardChoices.Layouts[1], Gtcrn = postfilter == BoardChoices.Postfilters[1] };
    }

    /// <summary>Only the microphone fields the operator changed, so other clients' edits survive; null when nothing changed.</summary>
    public static JsonObject? Patch(MicSettings before, MicSettings now)
    {
        var patch = new JsonObject();
        if (before.Directional != now.Directional) patch["directional"] = now.Directional;
        if (before.DenoiseAuto != now.DenoiseAuto) patch["denoise_auto"] = now.DenoiseAuto;
        if (before.Strength != now.Strength) patch["denoise_strength"] = now.Strength;
        if (before.Key3Ref != now.Key3Ref) patch["layout"] = BoardChoices.Layouts[now.Key3Ref ? 1 : 0];
        if (before.Gtcrn != now.Gtcrn) patch["postfilter"] = BoardChoices.Postfilters[now.Gtcrn ? 1 : 0];
        return patch.Count == 0 ? null : patch;
    }

    /// <summary>
    /// The board denoises with its array only while directional audio runs, and the manual level only while the board
    /// is not choosing it itself. GTCRN needs firmware built with it.
    /// </summary>
    public static (bool StrengthSlider, bool AutoBox, bool PostfilterBox) ControlsEnabled(bool directional, bool denoiseAuto, bool gtcrnMissing) =>
        (directional && !denoiseAuto, directional, directional && !gtcrnMissing);
}

/// <summary>What the board reports about its microphone audio path (show_mic_status).</summary>
public readonly record struct MicReport(int? EffectiveStrength, bool RawOnly, bool GtcrnMissing)
{
    /// <summary>Reads "microphone_report" from a config.get reply's data.</summary>
    public static MicReport Read(JsonNode? data)
    {
        var report = BoardJson.Item(data, "microphone_report");
        var effective = BoardJson.Item(report, "effective_strength");
        return new MicReport(
            BoardJson.IsNumber(effective) ? MicSettings.ClampPercent(BoardJson.Int(effective)) : null,
            BoardJson.IsTrue(BoardJson.Item(report, "raw_only")),
            // null until the board's audio bridge has a firmware reply: GTCRN stays selectable.
            BoardJson.IsFalse(BoardJson.Item(report, "postfilter_supported")));
    }

    /// <summary>The level next to the slider: the board's own level while auto denoise runs, otherwise the slider's.</summary>
    public string StrengthText(bool denoiseAuto, int slider) =>
        EffectiveStrength is { } effective && denoiseAuto ? $"Auto {effective}" : slider.ToString(System.Globalization.CultureInfo.InvariantCulture);
}
