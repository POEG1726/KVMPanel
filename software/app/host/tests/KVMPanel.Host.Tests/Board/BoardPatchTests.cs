using System.Text.Json.Nodes;
using KVMPanel.Host.Contracts.Board;

namespace KVMPanel.Host.Tests.Board;

/// <summary>settings_patch + remove_equal + read_pages of pc-telemetry companion_ui.c.</summary>
public class BoardPatchTests
{
    private const string Config =
        "{\"panel\":{\"brightness\":50,\"offline_sleep_min\":10,\"orientation\":\"normal\",\"language\":\"zh\"," +
        "\"pages\":[\"home\",\"ai\",\"apps\",\"media\"],\"start_page\":\"home\",\"thresholds\":{\"cpu.temp\":85,\"gpu.temp\":80}," +
        "\"hidden_metrics\":[\"net.eth0.rx\"]},\"keys\":{\"chord_tap\":\"toggle_screen\",\"chord_hold\":\"stop_mcp\"}," +
        "\"usb\":{\"net_mode\":\"ncm\",\"keyboard\":true,\"mouse_rel\":true,\"mouse_abs\":true,\"mouse_merge\":false,\"storage\":true," +
        "\"net\":true,\"acm\":false,\"telemetry\":true,\"microphone\":false},\"kvm\":{\"enabled\":true}," +
        "\"microphone\":{\"directional\":true,\"denoise_auto\":true,\"denoise_strength\":40,\"layout\":\"key4\",\"postfilter\":\"wiener\"}}";

    private static readonly JsonNode Current = JsonNode.Parse(Config)!;

    /// <summary>The form exactly as read from <see cref="Config"/>.</summary>
    private static BoardForm Unchanged() => new(
        50, 10, 0, 1, ["home", "ai", "apps", "media"], 0, "{\"cpu.temp\":85,\"gpu.temp\":80}", "[\"net.eth0.rx\"]",
        2, 5, 0, [true, true, true, false, true, true, false, true, false], true, MicSettings.Read(Current));

    private static string Patch(BoardForm form)
    {
        var (result, error) = BoardPatch.Build(form, Current, MicSettings.Read(Current));
        Assert.Null(error);
        return BoardJson.Print(result);
    }

    [Fact]
    public void UnchangedFormSendsNothing()
    {
        var (result, error) = BoardPatch.Build(Unchanged(), Current, MicSettings.Read(Current));
        Assert.Null(result);
        Assert.Equal("No settings changed.", error);
    }

    [Fact]
    public void OnlyChangedFieldsAreSent()
    {
        Assert.Equal("{\"patch\":{\"panel\":{\"brightness\":70}}}", Patch(Unchanged() with { Brightness = 70 }));
        Assert.Equal("{\"patch\":{\"keys\":{\"chord_hold\":\"pause_kvm\"},\"kvm\":{\"enabled\":false}}}",
                     Patch(Unchanged() with { ChordHold = 4, RemoteKvm = false }));
        Assert.Equal("{\"patch\":{\"keys\":{\"chord_tap\":\"cycle_brightness\"}}}",
                     Patch(Unchanged() with { ChordTap = 3 }));
        Assert.Equal("{\"patch\":{\"usb\":{\"net_mode\":\"rndis\",\"acm\":true}}}",
                     Patch(Unchanged() with { NetMode = 1, Usb = [true, true, true, false, true, true, true, true, false] }));
    }

    [Fact]
    public void FieldOrderFollowsTheOldWindow()
    {
        Assert.Equal("{\"patch\":{\"panel\":{\"offline_sleep_min\":0,\"orientation\":\"left\",\"pages\":[\"home\",\"media\"],\"start_page\":\"media\"}," +
                     "\"microphone\":{\"denoise_auto\":false,\"denoise_strength\":70}}}",
                     Patch(Unchanged() with
                     {
                         SleepMinutes = 0, Orientation = 3, Pages = ["home", "media"], StartPage = 3,
                         Mic = MicSettings.Read(Current) with { DenoiseAuto = false, Strength = 70 },
                     }));
    }

    [Fact]
    public void DeletedThresholdIsSentAsNullAndEqualOnesAreDropped()
    {
        Assert.Equal("{\"patch\":{\"panel\":{\"thresholds\":{\"gpu.temp\":null}}}}", Patch(Unchanged() with { Thresholds = "{\"cpu.temp\":85}" }));
        Assert.Equal("{\"patch\":{\"panel\":{\"thresholds\":{\"cpu.temp\":90,\"disk.temp\":60}}}}",
                     Patch(Unchanged() with { Thresholds = "{ \"cpu.temp\": 90, \"gpu.temp\": 80.0, \"disk.temp\": 60 }" }));
        Assert.Equal("{\"patch\":{\"panel\":{\"hidden_metrics\":[]}}}", Patch(Unchanged() with { HiddenMetrics = "[]" }));
    }

    [Theory]
    [InlineData(101, 10)]
    [InlineData(-1, 10)]
    [InlineData(50, 121)]
    [InlineData(null, 10)]
    [InlineData(50, null)]
    public void RangeIsChecked(int? brightness, int? sleep)
    {
        var (result, error) = BoardPatch.Build(Unchanged() with { Brightness = brightness, SleepMinutes = sleep }, Current, MicSettings.Read(Current));
        Assert.Null(result);
        Assert.Equal("Brightness is 0–100% and screen-off time 0–120 minutes.", error);
    }

    [Theory]
    [InlineData("[1]", "[]")]          // thresholds must be an object
    [InlineData("{}", "{}")]           // hidden metrics must be an array
    [InlineData("{\"a\":1} x", "[]")]  // trailing text
    [InlineData("", "[]")]
    public void JsonFieldsAreChecked(string thresholds, string hidden)
    {
        var (result, error) = BoardPatch.Build(Unchanged() with { Thresholds = thresholds, HiddenMetrics = hidden }, Current, MicSettings.Read(Current));
        Assert.Null(result);
        Assert.Equal("Check the page order, the start page, the thresholds object and the hidden metrics array.", error);
    }

    [Theory]
    [InlineData("home,ai,apps,media", 0, "[\"home\",\"ai\",\"apps\",\"media\"]")]
    [InlineData(" home , media\tai", 1, "[\"home\",\"media\",\"ai\"]")]
    [InlineData("ai,home", 0, "[\"ai\",\"home\"]")]
    [InlineData("ai,apps", 1, null)]               // home is required
    [InlineData("home,home", 0, null)]             // each page once
    [InlineData("home,settings", 0, null)]         // unknown page
    [InlineData("home,ai", 3, null)]               // start page not shown
    [InlineData("home", 4, null)]                  // start index out of range
    [InlineData("home", -1, null)]
    public void PageOrderRules(string text, int start, string? expected)
    {
        var pages = BoardPatch.ReadPages(text, start);
        Assert.Equal(expected, pages is null ? null : BoardJson.Print(pages));
    }

    [Fact]
    public void RemoveEqualKeepsNewAndChangedMembersOnly()
    {
        var patch = JsonNode.Parse("{\"a\":{\"x\":1,\"y\":{\"z\":2}},\"b\":[1,2],\"c\":null,\"d\":{},\"e\":\"new\",\"f\":{\"g\":1}}")!.AsObject();
        BoardPatch.RemoveEqual(patch, JsonNode.Parse("{\"a\":{\"x\":1,\"y\":{\"z\":3}},\"b\":[1,2],\"c\":null,\"e\":\"old\"}"));
        Assert.Equal("{\"a\":{\"y\":{\"z\":2}},\"e\":\"new\",\"f\":{\"g\":1}}", BoardJson.Print(patch));
    }

    [Fact]
    public void CompareFollowsCJson()
    {
        Assert.True(BoardJson.Equal(JsonNode.Parse("{\"a\":1,\"b\":[true,null]}"), JsonNode.Parse("{\"b\":[true,null],\"a\":1.0}")));
        Assert.False(BoardJson.Equal(JsonNode.Parse("{\"a\":1}"), JsonNode.Parse("{\"a\":1,\"b\":2}")));
        Assert.False(BoardJson.Equal(JsonNode.Parse("[1,2]"), JsonNode.Parse("[2,1]")));
        Assert.False(BoardJson.Equal(JsonNode.Parse("\"1\""), JsonNode.Parse("1")));
        Assert.True(BoardJson.Equal(null, JsonNode.Parse("null")));
    }
}
