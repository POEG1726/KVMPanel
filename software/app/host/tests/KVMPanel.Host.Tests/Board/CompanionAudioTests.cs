using System.Text.Json.Nodes;
using KVMPanel.Host.Contracts.Board;

namespace KVMPanel.Host.Tests.Board;

/// <summary>Port of companion_audio_test in pc-telemetry companion_ui.c.</summary>
public class CompanionAudioTests
{
    private static string? Print(JsonObject? patch) => patch is null ? null : BoardJson.Print(patch);

    [Fact]
    public void MissingSectionKeepsBoardDefaults()
    {
        var now = MicSettings.Read(JsonNode.Parse("{\"panel\":{\"brightness\":50},\"usb\":{\"storage\":false}}"));
        Assert.True(now.Directional);
        Assert.True(now.DenoiseAuto);
        Assert.Equal(40, now.Strength);
        Assert.False(now.Key3Ref);
        Assert.False(now.Gtcrn);
    }

    private static MicSettings Before() => MicSettings.Read(JsonNode.Parse(
        "{\"microphone\":{\"directional\":true,\"denoise_auto\":true,\"denoise_strength\":40,\"layout\":\"key4\",\"postfilter\":\"wiener\"}}"));

    [Fact]
    public void ExplicitSectionReadsAndUnchangedGivesNoPatch()
    {
        var before = Before();
        Assert.Equal(new MicSettings(true, true, 40, false, false), before);
        Assert.Null(MicSettings.Patch(before, before));
    }

    [Fact]
    public void PatchHoldsOnlyChangedFields()
    {
        var before = Before();
        Assert.Equal("{\"denoise_auto\":false,\"denoise_strength\":70}",
                     Print(MicSettings.Patch(before, before with { DenoiseAuto = false, Strength = 70 })));
        Assert.Equal("{\"layout\":\"key3_ref\"}", Print(MicSettings.Patch(before, before with { Key3Ref = true })));
    }

    [Theory]
    [InlineData(true, true, false, false, true, true)]
    [InlineData(true, false, false, true, true, true)]
    [InlineData(false, true, false, false, false, false)]
    [InlineData(false, false, false, false, false, false)]
    [InlineData(true, true, true, false, true, false)]
    [InlineData(false, false, true, false, false, false)]
    public void ControlEnablingRules(bool directional, bool denoiseAuto, bool gtcrnMissing, bool slider, bool autoBox, bool postfilter)
    {
        Assert.Equal((slider, autoBox, postfilter), MicSettings.ControlsEnabled(directional, denoiseAuto, gtcrnMissing));
    }

    [Fact]
    public void PostfilterReadsAndPatchesBothWays()
    {
        Assert.True(MicSettings.Read(JsonNode.Parse("{\"microphone\":{\"postfilter\":\"gtcrn\"}}")).Gtcrn);
        var before = Before();
        var now = before with { Gtcrn = true };
        Assert.Equal("{\"postfilter\":\"gtcrn\"}", Print(MicSettings.Patch(before, now)));
        Assert.Equal("{\"postfilter\":\"wiener\"}", Print(MicSettings.Patch(now, before)));
    }

    [Theory]
    [InlineData(0, 0)]
    [InlineData(2, 0)]
    [InlineData(3, 5)]
    [InlineData(42, 40)]
    [InlineData(43, 45)]
    [InlineData(98, 100)]
    [InlineData(100, 100)]
    public void StrengthSnapsToFive(int position, int snapped) => Assert.Equal(snapped, MicSettings.Snap(position));

    [Fact]
    public void ReportShowsAutomaticLevelOnlyWhileAuto()
    {
        var report = MicReport.Read(JsonNode.Parse(
            "{\"microphone_report\":{\"effective_strength\":63,\"raw_only\":true,\"postfilter_supported\":false}}"));
        Assert.Equal(new MicReport(63, true, true), report);
        Assert.Equal("Auto 63", report.StrengthText(true, 40));
        Assert.Equal("40", report.StrengthText(false, 40));
        var unknown = MicReport.Read(JsonNode.Parse("{\"microphone_report\":{\"postfilter_supported\":null}}"));
        Assert.Equal(new MicReport(null, false, false), unknown);
        Assert.Equal("40", unknown.StrengthText(true, 40));
    }
}
