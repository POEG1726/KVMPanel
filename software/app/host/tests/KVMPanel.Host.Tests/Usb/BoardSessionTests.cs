using System.Text.Json.Nodes;
using KVMPanel.Host.Core.Usb;

namespace KVMPanel.Host.Tests.Usb;

/// <summary>companion_ui.c's transport over a simulated board: token, follow-ups, usb.apply verification, ping.</summary>
public sealed class BoardSessionTests : IDisposable
{
    private readonly FakeBoard board = new();
    private readonly FakeClock clock = new();
    private readonly ManualResetEvent cancel = new(false);
    private readonly BoardSession session;
    private readonly UsbLink link;
    private bool mustChange;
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
        var method = CJson.StringItem(request, "method");
        var token = CJson.StringItem(request, "token");
        switch (method)
        {
            case "ping":
                return Ok();
            case "auth.login":
                return CJson.StringItem(request, "password") == "pw"
                    ? Ok(new JsonObject { ["token"] = "tok-1", ["must_change_password"] = mustChange })
                    : new JsonObject { ["ok"] = false, ["error"] = "invalid_credentials" };
        }
        if (token != "tok-1")
            return new JsonObject { ["ok"] = false, ["error"] = "unauthenticated" };
        switch (method)
        {
            case "auth.password":
                mustChange = false;
                return Ok();
            case "config.get":
                return configs.Count > 0 ? configs.Dequeue() : Config(true, true);
            default:
                return Ok();
        }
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

    private void Login()
    {
        var result = Call("auth.login", new JsonObject { ["username"] = "admin", ["password"] = "pw" });
        Assert.True(CJson.IsTrue(result, "ok"));
    }

    [Fact]
    public void LoginStoresTokenAndReadsConfig()
    {
        var result = Call("auth.login", new JsonObject { ["username"] = "admin", ["password"] = "pw" });
        Assert.Equal(CJson.PrintString(Config(true, true)), CJson.PrintString(result));
        Assert.Equal([
            "{\"method\":\"auth.login\",\"username\":\"admin\",\"password\":\"pw\"}",
            "{\"method\":\"config.get\",\"token\":\"tok-1\"}",
        ], board.Snapshot(board.Requests));
        Assert.True(session.Status.LoggedIn);
        Assert.False(session.Status.NeedsPasswordChange);
        Assert.True(session.Peer);

        Call("config.patch", new JsonObject { ["patch"] = new JsonObject { ["panel"] = new JsonObject { ["brightness"] = 80 } } });
        Assert.Equal("{\"patch\":{\"panel\":{\"brightness\":80}},\"method\":\"config.patch\",\"token\":\"tok-1\"}",
                     board.Snapshot(board.Requests)[2]);

        session.Logout();
        Assert.False(session.Status.LoggedIn);
        Assert.Equal("{\"error\":\"auth_required\"}", CJson.PrintString(Call("config.get")));
        Assert.Equal(3, board.Snapshot(board.Requests).Count);
    }

    [Fact]
    public void CallsWithoutTokenOrLinkFailLocally()
    {
        Assert.Equal("{\"error\":\"auth_required\"}", CJson.PrintString(Call("config.get")));
        Assert.Equal("{\"error\":\"unknown_method\"}", CJson.PrintString(Call("update.bulk")));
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
    public void WrongPasswordKeepsLoggedOut()
    {
        var result = Call("auth.login", new JsonObject { ["username"] = "admin", ["password"] = "bad" });
        Assert.Equal("{\"ok\":false,\"error\":\"invalid_credentials\"}", CJson.PrintString(result));
        Assert.False(session.Status.LoggedIn);
    }

    [Fact]
    public void FirstLoginRequiresPasswordChange()
    {
        mustChange = true;
        var result = Call("auth.login", new JsonObject { ["username"] = "admin", ["password"] = "pw" });
        Assert.Equal("{\"error\":\"password_change_required\"}", CJson.PrintString(result));
        Assert.True(session.Status.NeedsPasswordChange);
        Assert.False(session.Status.LoggedIn);
        Assert.Single(board.Snapshot(board.Requests));

        result = Call("auth.password", new JsonObject { ["old"] = "pw", ["new"] = "pw2" });
        Assert.True(CJson.IsTrue(result, "ok"));
        Assert.Equal([
            "{\"method\":\"auth.password\",\"old\":\"pw\",\"new\":\"pw2\",\"token\":\"tok-1\"}",
            "{\"method\":\"config.get\",\"token\":\"tok-1\"}",
        ], board.Snapshot(board.Requests)[1..]);
        Assert.False(session.Status.NeedsPasswordChange);
        Assert.True(session.Status.LoggedIn);
    }

    [Fact]
    public void ExpiredTokenLogsOut()
    {
        Login();
        board.Handler = _ => new JsonObject { ["ok"] = false, ["error"] = "session_expired" };
        Call("config.get");
        Assert.False(session.Status.LoggedIn);
    }

    [Fact]
    public void UsbApplyVerifiesAfterReconnect()
    {
        Login();
        var reconnected = new List<JsonObject>();
        session.Reconnected += reconnected.Add;
        Assert.True(CJson.IsTrue(Call("usb.apply"), "ok"));
        Assert.True(session.Status.Reconnecting);
        Assert.False(session.Peer);
        Assert.NotEqual(long.MaxValue, session.Deadline);

        // Re-enumeration: the token survives while the check is pending.
        session.Detach();
        Assert.Equal(UsbResult.Ok, session.Service(null, cancel));
        int sent = board.Snapshot(board.Requests).Count;
        clock.Advance(1400);
        configs.Enqueue(Config(true, false));
        Assert.Equal(UsbResult.Ok, session.Service(link, cancel));
        Assert.Empty(reconnected);
        Assert.Equal("{\"method\":\"config.get\",\"token\":\"tok-1\"}", board.Snapshot(board.Requests)[sent]);

        clock.Advance(650);
        Assert.Equal(UsbResult.Ok, session.Service(link, cancel));
        Assert.Single(reconnected);
        Assert.Equal(CJson.PrintString(Config(true, true)), CJson.PrintString(reconnected[0]));
        Assert.False(session.Status.Reconnecting);
        Assert.Equal(1, session.Status.Reconnected);
        Assert.Equal(long.MaxValue, session.Deadline);
        Assert.True(session.Status.LoggedIn);
    }

    [Fact]
    public void UsbApplyTimesOut()
    {
        Login();
        var reconnected = new List<JsonObject>();
        session.Reconnected += reconnected.Add;
        Call("usb.apply");
        session.Detach();
        clock.Advance(1400 + 12000);
        Assert.Equal(UsbResult.Ok, session.Service(null, cancel));
        Assert.Equal(["{\"error\":\"usb_reconnect_timeout\"}"], reconnected.Select(r => CJson.PrintString(r)));
        Assert.False(session.Status.Reconnecting);
        Assert.Equal(0, session.Status.Reconnected);
        // With the check over, the next detach forgets the token.
        session.Detach();
        Assert.False(session.Status.LoggedIn);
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
        var request = new BoardRequest(BoardOperation.Login, "auth.login", new JsonObject());
        session.Enqueue(request);
        Assert.True(session.Withdraw(request));
        Assert.False(session.Pending);
        Assert.False(session.Withdraw(request));
    }
}
