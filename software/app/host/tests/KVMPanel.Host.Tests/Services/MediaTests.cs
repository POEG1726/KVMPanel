// Checks for the media card ported from pc-telemetry media.cpp: the artwork fit and PNG budget, the card text
// budget and the timeline maths. The C module had no self-tests of its own, so these follow its rules directly.

using System.Text.Json.Nodes;
using KVMPanel.Host.Core.Services;
using Windows.Graphics.Imaging;
using Windows.Storage.Streams;

namespace KVMPanel.Host.Tests.Services;

public class MediaTests
{
    private static double Num(JsonObject card, string key) => card[key]!.GetValue<double>();

    [Theory]
    [InlineData(200u, 140u, 96u, 96u, 67u)]
    [InlineData(100u, 100u, 96u, 96u, 96u)]
    [InlineData(64u, 64u, 96u, 64u, 64u)]
    [InlineData(10u, 100u, 96u, 9u, 96u)]
    [InlineData(1u, 1000u, 96u, 1u, 96u)]
    [InlineData(4096u, 2048u, 96u, 96u, 48u)]
    public void CoverFitsInsideTheEdgeWithoutUpScaling(uint width, uint height, uint edge, uint expectWidth,
                                                      uint expectHeight)
    {
        var (scaledWidth, scaledHeight) = Media.FitCover(width, height, edge);
        Assert.Equal(expectWidth, scaledWidth);
        Assert.Equal(expectHeight, scaledHeight);
        Assert.True(Math.Max(scaledWidth, scaledHeight) <= edge);
    }

    [Fact]
    public void CardTextKeepsUtf8InsideTheByteBudget()
    {
        Assert.Equal("", Media.CardText(""));
        Assert.Equal("track", Media.CardText("track"));
        Assert.Equal(new string('a', 120), Media.CardText(new string('a', 130)));
        Assert.Equal(new string('中', 40), Media.CardText(new string('中', 50)));
        /* the character that would straddle the budget is dropped whole */
        Assert.Equal(new string('a', 119), Media.CardText(new string('a', 119) + "中"));
    }

    [Fact]
    public void EmptyCardTextsAreNull()
    {
        var card = new JsonObject();
        Media.AddCardText(card, "title", "");
        Media.AddCardText(card, "artist", "  ");
        Assert.True(card["title"] is null);
        Assert.Equal("  ", card["artist"]!.GetValue<string>());
    }

    [Fact]
    public void DurationAndPositionComeFromTheTimeline()
    {
        var updated = new DateTimeOffset(2026, 12, 8, 12, 0, 0, TimeSpan.Zero);
        var card = new JsonObject();
        Media.AddTimeline(card, TimeSpan.FromSeconds(10), TimeSpan.FromSeconds(110), TimeSpan.FromSeconds(20),
                          updated, playing: false, rate: 1.0, now: updated + TimeSpan.FromSeconds(30));
        Assert.Equal(100, Num(card, "duration_s"));
        /* not playing: the reported position stands, relative to the start of the item */
        Assert.Equal(10, Num(card, "position_s"));
    }

    [Fact]
    public void PlayingPositionRunsForwardAtThePlaybackRate()
    {
        var updated = new DateTimeOffset(2026, 12, 8, 12, 0, 0, TimeSpan.Zero);
        var card = new JsonObject();
        Media.AddTimeline(card, TimeSpan.Zero, TimeSpan.FromSeconds(100), TimeSpan.FromSeconds(10), updated,
                          playing: true, rate: 2.0, now: updated + TimeSpan.FromSeconds(5));
        Assert.Equal(20, Num(card, "position_s"));

        /* ... and never past the end */
        var late = new JsonObject();
        Media.AddTimeline(late, TimeSpan.Zero, TimeSpan.FromSeconds(100), TimeSpan.FromSeconds(99), updated,
                          playing: true, rate: 4.0, now: updated + TimeSpan.FromSeconds(10));
        Assert.Equal(100, Num(late, "position_s"));

        /* an update stamp in the future adds nothing */
        var early = new JsonObject();
        Media.AddTimeline(early, TimeSpan.Zero, TimeSpan.FromSeconds(100), TimeSpan.FromSeconds(10), updated,
                          playing: true, rate: 2.0, now: updated - TimeSpan.FromSeconds(5));
        Assert.Equal(10, Num(early, "position_s"));
    }

    [Fact]
    public void MissingPositionAndDurationAreNull()
    {
        var updated = new DateTimeOffset(2026, 12, 8, 12, 0, 0, TimeSpan.Zero);
        var noDuration = new JsonObject();
        Media.AddTimeline(noDuration, TimeSpan.Zero, TimeSpan.Zero, TimeSpan.Zero, updated,
                          playing: false, rate: 1.0, now: updated);
        Assert.True(noDuration["duration_s"] is null);
        Assert.True(noDuration["position_s"] is null);

        var negative = new JsonObject();
        Media.AddTimeline(negative, TimeSpan.FromSeconds(10), TimeSpan.FromSeconds(20), TimeSpan.FromSeconds(9),
                          updated, playing: false, rate: 1.0, now: updated);
        Assert.Equal(10, Num(negative, "duration_s"));
        Assert.True(negative["position_s"] is null);

        /* a duration but no position yet: 0 is a reading, not a gap */
        var atZero = new JsonObject();
        Media.AddTimeline(atZero, TimeSpan.Zero, TimeSpan.FromSeconds(30), TimeSpan.Zero, updated,
                          playing: false, rate: 1.0, now: updated);
        Assert.Equal(0, Num(atZero, "position_s"));
    }

    [Fact]
    public void WinRtZeroTimeMeansNeverUpdated()
    {
        Assert.False(Media.IsUpdated(DateTimeOffset.FromFileTime(0)));
        Assert.True(Media.IsUpdated(DateTimeOffset.UtcNow));
    }

    [Fact]
    public void CoverIsReEncodedInsideTheBudget()
    {
        using var source = Png(200, 140);
        var cover = new Media().CoverPng(source);
        Assert.NotEmpty(cover);
        var png = Convert.FromBase64String(cover);
        Assert.True(png.Length <= Media.CoverBudget, $"{png.Length} bytes is over the cover budget");
        Assert.Equal(new byte[] { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A }, png[..8]);
        Assert.Equal(96u, BigEndianUInt32(png, 16));
        Assert.Equal(67u, BigEndianUInt32(png, 20));
    }

    [Fact]
    public void CoverIgnoresEmptyAndOversizedSources()
    {
        var media = new Media();
        using var empty = new InMemoryRandomAccessStream();
        Assert.Equal("", media.CoverPng(empty));

        using var oversized = new InMemoryRandomAccessStream();
        var writer = new DataWriter(oversized.GetOutputStreamAt(0));
        var block = new byte[1 << 20];
        for (int i = 0; i < 5; ++i)
        {
            writer.WriteBytes(block);
            Await(writer.StoreAsync());
        }
        Await(writer.FlushAsync());
        Assert.True(oversized.Size > 4u * 1024u * 1024u);
        Assert.Equal("", media.CoverPng(oversized));
    }

    /// <summary>A gradient PNG of the given size, the shape artwork arrives in.</summary>
    private static InMemoryRandomAccessStream Png(uint width, uint height)
    {
        var stream = new InMemoryRandomAccessStream();
        var encoder = Await(BitmapEncoder.CreateAsync(BitmapEncoder.PngEncoderId, stream));
        encoder.SetPixelData(BitmapPixelFormat.Bgra8, BitmapAlphaMode.Straight, width, height, 96.0, 96.0,
                             Gradient(width, height));
        Await(encoder.FlushAsync());
        stream.Seek(0);
        return stream;
    }

    private static byte[] Gradient(uint width, uint height)
    {
        var pixels = new byte[width * height * 4];
        for (uint y = 0; y < height; ++y)
        {
            for (uint x = 0; x < width; ++x)
            {
                int at = (int)((y * width + x) * 4);
                pixels[at] = (byte)(x & 0xff);
                pixels[at + 1] = (byte)(y & 0xff);
                pixels[at + 2] = 0x80;
                pixels[at + 3] = 0xff;
            }
        }
        return pixels;
    }

    private static uint BigEndianUInt32(byte[] bytes, int at) =>
        ((uint)bytes[at] << 24) | ((uint)bytes[at + 1] << 16) | ((uint)bytes[at + 2] << 8) | bytes[at + 3];

    private static T Await<T>(Windows.Foundation.IAsyncOperation<T> operation) => operation.AsTask().GetAwaiter()
        .GetResult();

    private static void Await(Windows.Foundation.IAsyncAction action) => action.AsTask().GetAwaiter().GetResult();
}
