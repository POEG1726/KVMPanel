using System.Text.Json.Nodes;
using KVMPanel.Host.Core.Usb;

namespace KVMPanel.Host.Tests.Usb;

/// <summary>companion_cards.c: the dashboard.publish message and once-only media/LLM actions.</summary>
public sealed class CompanionCardsTests : IDisposable
{
    private readonly FakeBoard board = new();
    private readonly FakeClock clock = new();
    private readonly ManualResetEvent cancel = new(false);
    private readonly FakeContext context = new();
    private readonly CompanionCards cards;
    private readonly UsbLink link;
    private readonly Queue<JsonNode> replies = new();

    public CompanionCardsTests()
    {
        cards = new CompanionCards(context, clock.Now, () => false);
        link = new UsbLink(board, new HostAgent(new FixtureSources()), clock.Now, () => false);
        board.Handler = _ => replies.Count > 0 ? replies.Dequeue() : new JsonObject { ["ok"] = true, ["data"] = new JsonObject() };
        var apps = new JsonArray();
        for (int i = 0; i < 26; ++i)
            apps.Add(new JsonObject { ["name"] = $"app{i}", ["cpu"] = i * 0.5 });
        context.ApplicationsValue = apps;
        context.QuotaValue = new JsonArray(new JsonObject { ["provider"] = "codex", ["used"] = 12.5 });
        context.MediaValue = new JsonObject { ["id"] = "t1", ["title"] = "Song", ["cover"] = "AAAA" };
        context.LlmValue = new JsonObject { ["state"] = "offline", ["can_start"] = true };
    }

    public void Dispose() => cancel.Dispose();

    private static string Apps(int count) =>
        "[" + string.Join(",", Enumerable.Range(0, count).Select(i => $"{{\"name\":\"app{i}\",\"cpu\":{CJson.Number(i * 0.5)}}}")) + "]";

    private const string Llm = "{\"state\":\"offline\",\"can_start\":true}";

    private string Tick()
    {
        int before = board.Snapshot(board.Requests).Count;
        Assert.Equal(UsbResult.Ok, cards.Tick(link, cancel));
        var requests = board.Snapshot(board.Requests);
        Assert.Equal(before + 1, requests.Count);
        return requests[^1];
    }

    private static JsonObject Actions(double media, double llm) => new()
    {
        ["ok"] = true,
        ["data"] = new JsonObject
        {
            ["media_action"] = "toggle", ["media_action_id"] = media,
            ["llm_action"] = "start", ["llm_action_id"] = llm,
        },
    };

    [Fact]
    public void ActionsRunOnceAndAreAcknowledged()
    {
        replies.Enqueue(Actions(7, 3));
        Assert.Equal("{\"data\":{\"media\":{\"id\":\"t1\",\"title\":\"Song\",\"cover\":\"AAAA\"}," +
                     "\"quotas\":[{\"provider\":\"codex\",\"used\":12.5}],\"applications\":" + Apps(24) +
                     ",\"llm\":" + Llm + "},\"method\":\"dashboard.publish\"}", Tick());
        Assert.Equal(["toggle"], context.MediaActions);
        Assert.Equal(["start"], context.LlmActions);

        // Not due yet: nothing is published before the next second.
        Assert.Equal(UsbResult.Ok, cards.Tick(link, cancel));
        Assert.Single(board.Snapshot(board.Requests));

        // The board repeats the same ids until it sees the ACK: they are not run again.
        clock.Advance(1000);
        replies.Enqueue(Actions(7, 3));
        Assert.Equal("{\"data\":{\"applications\":" + Apps(24) + ",\"llm\":" + Llm +
                     "},\"method\":\"dashboard.publish\",\"media_ack\":7,\"llm_ack\":3}", Tick());
        Assert.Single(context.MediaActions);
        Assert.Single(context.LlmActions);

        clock.Advance(1000);
        Assert.EndsWith(",\"method\":\"dashboard.publish\",\"media_ack\":7,\"llm_ack\":3}", Tick());
        clock.Advance(1000);
        Assert.EndsWith(",\"method\":\"dashboard.publish\"}", Tick());

        // After the 10 s cache the same id counts as a new command.
        clock.Advance(10000);
        replies.Enqueue(Actions(7, 4));
        var message = Tick();
        Assert.Contains("\"media\":{\"id\":\"t1\",\"title\":\"Song\"}", message); // same track: cover omitted
        Assert.DoesNotContain("\"quotas\":", message); // quotas refresh every 45 s
        Assert.Equal(["toggle", "toggle"], context.MediaActions);
        Assert.Equal(["start", "start"], context.LlmActions);
    }

    [Fact]
    public void ChangesArePublishedImmediately()
    {
        Tick();
        clock.Advance(1000);
        context.QuotaValue = new JsonArray(new JsonObject { ["provider"] = "codex", ["used"] = 13 });
        context.MediaValue = new JsonObject { ["id"] = "t2", ["title"] = "Next", ["cover"] = "AAAA" };
        Assert.StartsWith("{\"data\":{\"media\":{\"id\":\"t2\",\"title\":\"Next\",\"cover\":\"AAAA\"},\"quotas\":[{\"provider\":\"codex\",\"used\":13}]",
                          Tick());
    }

    [Fact]
    public void InvalidActionsAreIgnoredAndNullCardsClear()
    {
        context.MediaValue = null;
        context.QuotaValue = null;
        replies.Enqueue(new JsonObject
        {
            ["ok"] = true,
            ["data"] = new JsonObject
            {
                ["media_action"] = "eject", ["media_action_id"] = 5,
                ["llm_action"] = "load", ["llm_action_id"] = 1.5,
            },
        });
        Assert.Equal("{\"data\":{\"media\":null,\"quotas\":null,\"applications\":" + Apps(24) + ",\"llm\":" + Llm +
                     "},\"method\":\"dashboard.publish\"}", Tick());
        Assert.Empty(context.MediaActions);
        Assert.Empty(context.LlmActions);
        clock.Advance(1000);
        Assert.EndsWith("\"method\":\"dashboard.publish\"}", Tick());
    }

    [Fact]
    public void OldBoardBacksOffForThirtySeconds()
    {
        replies.Enqueue(new JsonObject { ["ok"] = false, ["error"] = "unknown_method" });
        Tick();
        Assert.True(cards.Deadline - clock.Now() > 29000);
    }

    [Fact]
    public void HardwareFollowsTheQuotaScheduleAndStopsWhenRefused()
    {
        context.HardwareValue = new JsonObject { ["cpu"] = "Ryzen 9 9950X3D" };
        Assert.Contains("\"hardware\":{\"cpu\":\"Ryzen 9 9950X3D\"}", Tick());
        clock.Advance(1000);
        Assert.DoesNotContain("hardware", Tick());
        clock.Advance(1000);
        context.HardwareValue = new JsonObject { ["cpu"] = "Ryzen 7 9800X3D" };
        Assert.Contains("\"hardware\":{\"cpu\":\"Ryzen 7 9800X3D\"}", Tick());
        clock.Advance(46000);
        replies.Enqueue(new JsonObject { ["ok"] = false, ["error"] = "invalid_dashboard_data" });
        Assert.Contains("hardware", Tick());
        clock.Advance(1000);
        Assert.DoesNotContain("hardware", Tick());
        cards.Detach();
        clock.Advance(1000);
        Assert.Contains("hardware", Tick());
    }

    [Fact]
    public void OversizedCoverIsDropped()
    {
        context.MediaValue = new JsonObject { ["id"] = "t1", ["cover"] = new string('A', 32769) };
        Assert.Contains("\"media\":{\"id\":\"t1\"}", Tick());
    }

    [Fact]
    public void A256PixelCoverAnd24ApplicationsGoInOnePublishOver16KiB()
    {
        var cover = new string('A', 32768);
        var apps = new JsonArray();
        for (int i = 0; i < 24; ++i)
            apps.Add(new JsonObject { ["name"] = new string('n', 90) + i, ["cpu_pct"] = 1.5, ["memory_bytes"] = 123456789 });
        context.ApplicationsValue = apps;
        context.MediaValue = new JsonObject { ["id"] = "t1", ["cover"] = cover };
        var message = Tick();
        int size = System.Text.Encoding.UTF8.GetByteCount(message);
        Assert.InRange(size, UsbLink.ReplyLimit + 1, UsbLink.RequestLimit);
        Assert.Contains($"\"cover\":\"{cover}\"", message);
        Assert.Equal(24, ((JsonArray)JsonNode.Parse(message)!["data"]!["applications"]!).Count);
    }

    [Fact]
    public void ACoverThatFailedIsNotResentForTheSameTrack()
    {
        context.MediaValue = new JsonObject { ["id"] = "t1", ["cover"] = new string('A', 8000) };
        replies.Enqueue(new JsonObject { ["ok"] = false, ["error"] = "invalid_body" });
        Assert.Contains("\"cover\":", Tick());

        // The same track goes out without its cover, and the board keeps showing the text.
        clock.Advance(1000);
        Assert.Contains("\"media\":{\"id\":\"t1\"}", Tick());
        clock.Advance(5000);
        Assert.DoesNotContain("\"cover\":", Tick());

        // A new track tries its own cover again.
        clock.Advance(1000);
        context.MediaValue = new JsonObject { ["id"] = "t2", ["cover"] = "AAAA" };
        Assert.Contains("\"media\":{\"id\":\"t2\",\"cover\":\"AAAA\"}", Tick());
    }
}
