using System.Text.Json.Nodes;
using KVMPanel.Host.Core.Usb;

namespace KVMPanel.Host.Tests.Usb;

/// <summary>companion_ui.c's transport over a simulated board: no token, usb.apply verification, ping.</summary>
public sealed class BoardSessionTests : IDisposable
{
    private readonly FakeBoard board = new();
    private readonly FakeClock clock = new();
    private readonly ManualResetEvent cancel = new(false);
    private readonly BoardSession session;
    private readonly UsbLink link;
    private readonly Queue<JsonNode> configs = new();

    public BoardSessionTests()
    {
        session = new BoardSession(clock.Now);
        link = new UsbLink(board, new HostAgent(new FixtureSources()), clock.Now, () => session.Pending);
        board.Handler = Answer;
    }

    public void Dispose() => cancel.Dispose();

    private static JsonObject Ok(JsonNode? data = null) => new() { ["ok"] = true, ["data"] = data ?? new JsonObject() };

    private JsonNode? Answer(JsonObject request)
    {
        // The board trusts its USB host: a request carrying a token is a host bug.
        if (request.ContainsKey("token"))
            return new JsonObject { ["ok"] = false, ["error"] = "unexpected_token" };
        return CJson.StringItem(request, "method") switch
        {
            "config.get" => configs.Count > 0 ? configs.Dequeue() : Config(true, true),
            _ => Ok(),
        };
    }

    private static JsonObject Config(bool configured, bool applied) => Ok(new JsonObject
    {
        ["config"] = new JsonObject { ["usb"] = new JsonObject { ["keyboard"] = true, ["storage"] = configured } },
        ["applied_usb"] = new JsonObject { ["storage"] = applied, ["keyboard"] = true },
    });

    private JsonObject Call(string method, JsonObject? parameters = null)
    {
        var request = new BoardRequest(BoardSession.OperationOf(method), method, parameters);
        session.Enqueue(request);
        Assert.True(session.Pending);
        Assert.Equal(UsbResult.Ok, session.Service(link, cancel));
        Assert.True(request.Completion.Task.IsCompletedSuccessfully);
#pragma warning disable xUnit1031 // completed synchronously on this thread
        return request.Completion.Task.Result;
#pragma warning restore xUnit1031
    }

    [Fact]
    public void ConfigCallsNeedNoLogin()
    {
        var result = Call("config.get");
        Assert.Equal(CJson.PrintString(Config(true, true)), CJson.PrintString(result));
        Assert.True(session.Peer);

        Call("config.patch", new JsonObject { ["patch"] = new JsonObject { ["panel"] = new JsonObject { ["brightness"] = 80 } } });
        // A stray token from the caller is not passed on.
        Call("config.get", new JsonObject { ["token"] = "old" });
        Assert.Equal([
            "{\"method\":\"config.get\"}",
            "{\"patch\":{\"panel\":{\"brightness\":80}},\"method\":\"config.patch\"}",
            "{\"method\":\"config.get\"}",
        ], board.Snapshot(board.Requests));
        Assert.False(session.Status.Reconnecting);
    }

    [Fact]
    public void UnknownMethodsAndMissingLinkFailLocally()
    {
        Assert.Equal("{\"error\":\"unknown_method\"}", CJson.PrintString(Call("update.bulk")));
        Assert.Equal("{\"error\":\"unknown_method\"}", CJson.PrintString(Call("auth.login")));
        var request = new BoardRequest(BoardOperation.Get, "config.get", null);
        session.Enqueue(request);
        session.Service(null, cancel);
        Assert.True(request.Completion.Task.IsCompletedSuccessfully);
#pragma warning disable xUnit1031 // completed synchronously on this thread
        Assert.Equal("{\"error\":\"usb_disconnected\"}", CJson.PrintString(request.Completion.Task.Result));
#pragma warning restore xUnit1031
        Assert.Empty(board.Snapshot(board.Requests));
    }

    [Fact]
    public void BoardErrorsArePassedOn()
    {
        board.Handler = _ => new JsonObject { ["ok"] = false, ["error"] = "usb_companion_required" };
        Assert.Equal("{\"ok\":false,\"error\":\"usb_companion_required\"}", CJson.PrintString(Call("usb.apply")));
        Assert.False(session.Status.Reconnecting);
    }

    [Fact]
    public void UsbApplyVerifiesAfterReconnect()
    {
        var reconnected = new List<JsonObject>();
        session.Reconnected += reconnected.Add;
        Assert.True(CJson.IsTrue(Call("usb.apply"), "ok"));
        Assert.True(session.Status.Reconnecting);
        Assert.False(session.Peer);
        Assert.NotEqual(long.MaxValue, session.Deadline);

        // Re-enumeration: the check goes on after the link is back.
        session.Detach();
        Assert.Equal(UsbResult.Ok, session.Service(null, cancel));
        int sent = board.Snapshot(board.Requests).Count;
        clock.Advance(1400);
        configs.Enqueue(Config(true, false));
        Assert.Equal(UsbResult.Ok, session.Service(link, cancel));
        Assert.Empty(reconnected);
        Assert.Equal("{\"method\":\"config.get\"}", board.Snapshot(board.Requests)[sent]);

        clock.Advance(650);
        Assert.Equal(UsbResult.Ok, session.Service(link, cancel));
        Assert.Single(reconnected);
        Assert.Equal(CJson.PrintString(Config(true, true)), CJson.PrintString(reconnected[0]));
        Assert.False(session.Status.Reconnecting);
        Assert.Equal(1, session.Status.Reconnected);
        Assert.Equal(long.MaxValue, session.Deadline);
    }

    [Fact]
    public void UsbApplyTimesOut()
    {
        var reconnected = new List<JsonObject>();
        session.Reconnected += reconnected.Add;
        Call("usb.apply");
        session.Detach();
        clock.Advance(1400 + 12000);
        Assert.Equal(UsbResult.Ok, session.Service(null, cancel));
        Assert.Equal(["{\"error\":\"usb_reconnect_timeout\"}"], reconnected.Select(r => CJson.PrintString(r)));
        Assert.False(session.Status.Reconnecting);
        Assert.Equal(0, session.Status.Reconnected);
        Assert.Equal(long.MaxValue, session.Deadline);
    }

    [Fact]
    public void PingFindsTheCompanionAndDetachForgetsIt()
    {
        Assert.Equal(UsbResult.Ok, session.Service(link, cancel));
        Assert.Equal(["{\"method\":\"ping\"}"], board.Snapshot(board.Requests));
        Assert.True(session.Peer);
        session.Detach();
        Assert.False(session.Peer);
        board.Handler = _ => new JsonObject { ["ok"] = false, ["error"] = "unknown_method" };
        session.Service(link, cancel);
        Assert.False(session.Peer);
        // The next ping waits 20 s.
        session.Service(link, cancel);
        Assert.Equal(2, board.Snapshot(board.Requests).Count);
    }

    [Fact]
    public void WithdrawnRequestIsNotSent()
    {
        var request = new BoardRequest(BoardOperation.Get, "config.get", new JsonObject());
        session.Enqueue(request);
        Assert.True(session.Withdraw(request));
        Assert.False(session.Pending);
        Assert.False(session.Withdraw(request));
    }
}
