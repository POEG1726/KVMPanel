// Checks for the quota windows, the Codex RPC reply shapes and the Claude status-line cache ported from
// pc-telemetry ai_quota.c. The C module had no self-tests of its own, so these follow its rules directly.

using System.Text;
using System.Text.Json.Nodes;
using KVMPanel.Host.Core.Services;

namespace KVMPanel.Host.Tests.Services;

public class AiQuotaTests : IDisposable
{
    private readonly string _localAppData =
        Path.Combine(Path.GetTempPath(), "kvmpanel-tests", "ai-quota-" + Guid.NewGuid().ToString("N")[..8]);

    public AiQuotaTests() => Directory.CreateDirectory(_localAppData);

    public void Dispose()
    {
        try
        {
            Directory.Delete(_localAppData, true);
        }
        catch (IOException)
        {
        }
    }

    private string CachePath => Path.Combine(_localAppData, AiQuota.CacheDirectory, AiQuota.CacheFile);

    private static AiQuota.Window Unread(string label) => new(label, double.NaN, 0, 0, false);

    private static double Num(JsonObject item, string key) => item[key]!.GetValue<double>();

    [Fact]
    public void CardListsCodexThenClaudeWithNullReadings()
    {
        var snapshot = AiQuota.BuildSnapshot([Unread("Primary"), Unread("")], [Unread("5 h"), Unread("7 d")], 1000000);
        Assert.Equal(
            """
            [{"provider":"codex","label":"Primary","used_percent":null,"reset_at":null,"observed_at":null},{"provider":"claude","label":"5 h","used_percent":null,"reset_at":null,"observed_at":null},{"provider":"claude","label":"7 d","used_percent":null,"reset_at":null,"observed_at":null}]
            """,
            snapshot.ToJsonString());
    }

    [Fact]
    public void FreshWindowsKeepTheirReadings()
    {
        const long now = 1_800_000_000;
        AiQuota.Window[] windows = [new AiQuota.Window("5 h", 42.5, now + 3600, now, true)];
        var item = (JsonObject)AiQuota.BuildSnapshot([], windows, now)[0]!;
        Assert.Equal("claude", item["provider"]!.GetValue<string>());
        Assert.Equal(42.5, Num(item, "used_percent"));
        Assert.Equal(now + 3600, Num(item, "reset_at"));
        Assert.Equal(now, Num(item, "observed_at"));
    }

    [Fact]
    public void StaleFutureAndResetWindowsReadAsAbsent()
    {
        const long now = 1_800_000_000;
        var stale = new AiQuota.Window("5 h", 42, now + 3600, now - AiQuota.StaleSeconds - 1, true);
        var future = new AiQuota.Window("7 d", 42, now + 3600, now + 61, true);
        var reset = new AiQuota.Window("Primary", 42, now, now, true);
        var array = AiQuota.BuildSnapshot([reset], [stale, future], now);
        foreach (var node in array)
        {
            var item = (JsonObject)node!;
            Assert.True(item["used_percent"] is null, $"{item["label"]} used_percent");
            Assert.True(item["reset_at"] is null, $"{item["label"]} reset_at");
            Assert.NotNull(item["observed_at"]);
        }
        Assert.Equal(3, array.Count);
    }

    [Theory]
    [InlineData("{\"windowDurationMins\":1440}", "1 d")]
    [InlineData("{\"windowDurationMins\":10080}", "7 d")]
    [InlineData("{\"windowDurationMins\":300}", "5 h")]
    [InlineData("{\"windowDurationMins\":60}", "1 h")]
    [InlineData("{\"windowDurationMins\":90}", "90 min")]
    [InlineData("{\"windowDurationMins\":1}", "1 min")]
    [InlineData("{\"windowDurationMins\":0}", "Secondary")]
    [InlineData("{\"windowDurationMins\":-5}", "Secondary")]
    [InlineData("{\"windowDurationMins\":600001}", "Secondary")]
    [InlineData("{\"windowDurationMins\":1.5}", "Secondary")]
    [InlineData("{\"windowDurationMins\":\"300\"}", "Secondary")]
    [InlineData("{}", "Secondary")]
    public void CodexWindowLabelFromDuration(string json, string expected) =>
        Assert.Equal(expected, AiQuota.CodexWindowLabel(JsonNode.Parse(json), "Secondary"));

    [Theory]
    [InlineData("{\"used_percent\":42}", true, 0)]
    [InlineData("{\"used_percent\":0}", true, 0)]
    [InlineData("{\"used_percent\":100}", true, 0)]
    [InlineData("{\"used_percent\":-1}", false, 0)]
    [InlineData("{\"used_percent\":101}", false, 0)]
    [InlineData("{\"used_percent\":\"42\"}", false, 0)]
    [InlineData("{}", false, 0)]
    public void OnlyAPercentInTheRangeIsAReading(string json, bool hasUsed, long resetAt)
    {
        var window = AiQuota.GetWindow(JsonNode.Parse(json), "used_percent", "reset_at", 1000);
        Assert.Equal(hasUsed, window.HasUsed);
        Assert.Equal(resetAt, window.ResetAt);
        Assert.Equal(hasUsed ? 1000 : 0, window.ObservedAt);
    }

    [Fact]
    public void AResetTimeAloneIsStillAnObservation()
    {
        var window = AiQuota.GetWindow(JsonNode.Parse("{\"reset_at\":2000}"), "used_percent", "reset_at", 1000);
        Assert.False(window.HasUsed);
        Assert.Equal(2000, window.ResetAt);
        Assert.Equal(1000, window.ObservedAt);
    }

    [Theory]
    [InlineData("1000", 1000)]
    [InlineData("0", 0)]
    [InlineData("-1", 0)]
    [InlineData("1.5", 0)]
    [InlineData("10000000000", 0)]
    [InlineData("\"1000\"", 0)]
    [InlineData("null", 0)]
    public void TimestampsAreWholePositiveSeconds(string json, long expected) =>
        Assert.Equal(expected, AiQuota.Timestamp(JsonNode.Parse(json)));

    private const long Future = 4_000_000_000;

    /// <summary>A status-line payload with the test clock times in place of the FUTURE tokens.</summary>
    private static string WithTimes(string payload) =>
        payload.Replace("FUTURE_WEEK", (Future + 604800).ToString()).Replace("FUTURE", Future.ToString());

    [Theory]
    [InlineData("""{"result":{"rateLimitsByLimitId":{"codex":%s}}}""")]
    [InlineData("""{"result":{"rateLimits":%s}}""")]
    public void CodexWindowsComeFromEitherReplyShape(string shape)
    {
        var reply = JsonNode.Parse(shape.Replace("%s",
            """
            {"primary":{"usedPercent":37.5,"resetsAt":4000000000,"windowDurationMins":10080},
             "secondary":{"usedPercent":4,"resetsAt":4000604800,"windowDurationMins":60}}
            """));
        var windows = new AiQuota.Window[2];
        Assert.True(AiQuota.ReadCodexWindows(reply, windows));
        Assert.Equal("7 d", windows[0].Label);
        Assert.Equal(37.5, windows[0].Used);
        Assert.Equal(Future, windows[0].ResetAt);
        Assert.Equal("1 h", windows[1].Label);
        Assert.Equal(4, windows[1].Used);
        Assert.True(windows[0].ObservedAt > 0);
    }

    [Fact]
    public void PlansAreNamedAndCarriedOnEachWindow()
    {
        var reply = JsonNode.Parse("""
            {"result":{"rateLimits":{"planType":"prolite","primary":{"usedPercent":1,"resetsAt":4000000000}}}}
            """);
        var windows = new AiQuota.Window[2];
        Assert.True(AiQuota.ReadCodexWindows(reply, windows));
        Assert.Equal("Pro Lite", windows[0].Plan);
        var item = (JsonObject)AiQuota.BuildSnapshot(windows, [], 1000000)[0]!;
        Assert.StartsWith("""{"provider":"codex","plan":"Pro Lite","label":"Primary","used_percent":null""", item.ToJsonString());
        Assert.Equal("Plus", AiQuota.CodexPlan(JsonValue.Create("plus")));
        Assert.Equal("Business", AiQuota.CodexPlan(JsonValue.Create("self_serve_business_usage_based")));
        Assert.Equal("Enterprise", AiQuota.CodexPlan(JsonValue.Create("ent26")));
        Assert.Null(AiQuota.CodexPlan(JsonValue.Create("unknown")));
        Assert.Null(AiQuota.CodexPlan(null));
        Assert.Equal("Max 20x", AiQuota.ClaudePlan("max", "default_claude_max_20x"));
        Assert.Equal("Max", AiQuota.ClaudePlan("max", "default_claude_ai"));
        Assert.Equal("Pro", AiQuota.ClaudePlan("pro", null));
        Assert.Null(AiQuota.ClaudePlan(" ", null));
    }

    [Fact]
    public void ClaudePlanIsReadWithoutTheTokens()
    {
        File.WriteAllText(Path.Combine(_localAppData, ".credentials.json"),
            """{"claudeAiOauth":{"accessToken":"x","subscriptionType":"max","rateLimitTier":"default_claude_max_5x"}}""");
        Assert.Equal("Max 5x", AiQuota.ReadClaudePlan(_localAppData));
        File.WriteAllText(Path.Combine(_localAppData, ".credentials.json"), "{not json");
        Assert.Null(AiQuota.ReadClaudePlan(_localAppData));
        Assert.Null(AiQuota.ReadClaudePlan(Path.Combine(_localAppData, "missing")));
        Assert.Equal(@"C:\Users\u\.claude", AiQuota.ClaudeConfigDirectory(null, @"C:\Users\u"));
        Assert.Equal(@"D:\cfg", AiQuota.ClaudeConfigDirectory(@"D:\cfg", @"C:\Users\u"));
    }

    [Fact]
    public void CodexWindowsWithoutLimitsAreAbsent()
    {
        Assert.False(AiQuota.ReadCodexWindows(JsonNode.Parse("""{"result":{}}"""), new AiQuota.Window[2]));
        Assert.False(AiQuota.ReadCodexWindows(null, new AiQuota.Window[2]));
    }

    [Fact]
    public void CodexSecondaryWithoutAnObjectHasNoLabel()
    {
        var windows = new AiQuota.Window[2];
        Assert.True(AiQuota.ReadCodexWindows(
            JsonNode.Parse("""{"result":{"rateLimits":{"primary":{"usedPercent":10,"windowDurationMins":1440}}}}"""),
            windows));
        Assert.Equal("1 d", windows[0].Label);
        Assert.Equal("", windows[1].Label);
        Assert.Equal(0, windows[1].ObservedAt);
    }

    [Fact]
    public void RpcWaitReturnsTheMatchingResponseOnly()
    {
        var bytes = Encoding.UTF8.GetBytes(
            "{\"jsonrpc\":\"2.0\",\"method\":\"noop\"}\n" +
            "{\"not json\n" +
            "{\"id\":1,\"result\":{}}\n" +
            "{\"id\":2,\"result\":{\"rateLimits\":{}}}\n");
        using var stream = new MemoryStream(bytes);
        var reply = AiQuota.WaitRpc(stream, 2, Environment.TickCount64 + 2000);
        Assert.Equal(2, reply!["id"]!.GetValue<double>());
    }

    [Fact]
    public void RpcWaitSkipsALineWithANul()
    {
        var bytes = new List<byte>();
        bytes.AddRange(Encoding.UTF8.GetBytes("{\"id\":2,"));
        bytes.Add(0);
        bytes.AddRange(Encoding.UTF8.GetBytes("}\n{\"id\":2,\"result\":{\"kept\":true}}\n"));
        using var stream = new MemoryStream([.. bytes]);
        var reply = AiQuota.WaitRpc(stream, 2, Environment.TickCount64 + 2000);
        Assert.True(reply!["result"]!["kept"]!.GetValue<bool>());
    }

    [Fact]
    public void RpcWaitStopsAtTheDeadline()
    {
        using var idle = new IdleStream();
        Assert.Null(AiQuota.WaitRpc(idle, 1, Environment.TickCount64 + 150));
        var bytes = Encoding.UTF8.GetBytes("{\"id\":7,\"result\":{}}\n");
        using var stream = new MemoryStream(bytes);
        Assert.Null(AiQuota.WaitRpc(stream, 1, Environment.TickCount64 + 2000));
    }

    [Fact]
    public void DocumentsMustBeBoundedCompleteJson()
    {
        Assert.Null(AiQuota.ReadDocument(new MemoryStream(Array.Empty<byte>())));
        Assert.Null(AiQuota.ReadDocument(new MemoryStream(Encoding.UTF8.GetBytes("not json"))));
        Assert.Null(AiQuota.ReadDocument(new MemoryStream(Encoding.UTF8.GetBytes("{\"a\":1} trailing"))));
        Assert.Null(AiQuota.ReadDocument(new MemoryStream(Encoding.UTF8.GetBytes("{\"a\":\0}"))));
        Assert.Null(AiQuota.ReadDocument(new MemoryStream(new string(' ', AiQuota.JsonLimit).Select(c => (byte)c).ToArray())));
        var valid = "{\"n\":" + new string(' ', AiQuota.JsonLimit - 7) + "1}";
        Assert.Equal(AiQuota.JsonLimit, Encoding.UTF8.GetByteCount(valid));
        Assert.Null(AiQuota.ReadDocument(new MemoryStream(Encoding.UTF8.GetBytes(valid))));
        Assert.Equal(1, ((JsonObject)AiQuota.ReadDocument(new MemoryStream(Encoding.UTF8.GetBytes("{\"n\":1}")))!)["n"]!
            .GetValue<double>());
    }

    [Fact]
    public void StatusLineStoresBothClaudeWindows()
    {
        var payload = WithTimes("""
            {"model":{"id":"claude"},"rate_limits":{
             "five_hour":{"used_percentage":37.5,"resets_at":FUTURE},
             "seven_day":{"used_percentage":6.25,"resets_at":FUTURE_WEEK}}}
            """);
        Assert.Equal(0, AiQuota.StatusLine(new StringReader(payload), TextWriter.Null, _localAppData));
        var cache = (JsonObject)JsonNode.Parse(File.ReadAllText(CachePath))!;
        Assert.Equal(37.5, Num(cache["five_hour"]!.AsObject(), "used_percent"));
        Assert.Equal(Future, Num(cache["five_hour"]!.AsObject(), "reset_at"));
        Assert.NotNull(cache["five_hour"]!["observed_at"]);
        Assert.Equal(6.25, Num(cache["seven_day"]!.AsObject(), "used_percent"));
        var windows = AiQuota.ReadClaude(_localAppData);
        Assert.NotNull(windows);
        Assert.Equal(new[] { "5 h", "7 d" }, windows!.Select(window => window.Label).ToArray());
        Assert.Equal(37.5, windows[0].Used);
        Assert.True(windows[1].HasUsed);
    }

    [Fact]
    public void StatusLineKeepsTheCacheForWindowsItDidNotSee()
    {
        Assert.Equal(0, AiQuota.StatusLine(new StringReader(WithTimes("""
            {"rate_limits":{"five_hour":{"used_percentage":20,"resets_at":FUTURE},
                            "seven_day":{"used_percentage":80,"resets_at":FUTURE_WEEK}}}
            """)), TextWriter.Null, _localAppData));
        Assert.Equal(0, AiQuota.StatusLine(new StringReader(WithTimes("""
            {"rate_limits":{"five_hour":{"used_percentage":30,"resets_at":FUTURE}}}
            """)), TextWriter.Null, _localAppData));
        var windows = AiQuota.ReadClaude(_localAppData)!;
        Assert.Equal(30, windows[0].Used);
        Assert.Equal(80, windows[1].Used);
    }

    [Fact]
    public void StatusLineDropsWindowsThatAlreadyReset()
    {
        long past = DateTimeOffset.UtcNow.ToUnixTimeSeconds() - 60;
        var payload = """
            {"rate_limits":{"five_hour":{"used_percentage":90,"resets_at":PAST}}}
            """.Replace("PAST", past.ToString());
        Assert.Equal(0, AiQuota.StatusLine(new StringReader(payload), TextWriter.Null, _localAppData));
        Assert.False(File.Exists(CachePath)); /* nothing fresh to store */
    }

    [Fact]
    public void StatusLineWithoutRateLimitsStoresNothing()
    {
        Assert.Equal(0, AiQuota.StatusLine(new StringReader("{\"model\":{\"id\":\"claude\"}}"), TextWriter.Null,
            _localAppData));
        Assert.False(File.Exists(CachePath));
    }

    [Theory]
    [InlineData("")]
    [InlineData("not json")]
    [InlineData("[1,2]")]
    [InlineData("{\"a\":1}}")]
    [InlineData("{\"a\":1} trailing")]
    public void StatusLineRejectsWhatItCannotParse(string payload) =>
        Assert.Equal(1, AiQuota.StatusLine(new StringReader(payload), TextWriter.Null, _localAppData));

    [Fact]
    public void CacheNeedsLocalAppData()
    {
        Assert.False(AiQuota.CachePaths("", out _, out _));
        Assert.Null(AiQuota.ReadClaude(""));
        Assert.False(AiQuota.WriteClaude([Unread("5 h"), Unread("7 d")], ""));
    }

    [Fact]
    public void CacheReadNeedsAStoredObject()
    {
        Assert.Null(AiQuota.ReadClaude(_localAppData)); /* nothing stored yet */
        var directory = Path.Combine(_localAppData, AiQuota.CacheDirectory);
        Directory.CreateDirectory(directory);
        File.WriteAllText(CachePath, "[1,2]");
        Assert.Null(AiQuota.ReadClaude(_localAppData));
        File.WriteAllText(CachePath, "junk");
        Assert.Null(AiQuota.ReadClaude(_localAppData));
    }

    [Fact]
    public void CodexExecutableChecksTheOverrideThenPathThenTheDesktopInstall()
    {
        var pathDirectory = Path.Combine(_localAppData, "tools");
        Directory.CreateDirectory(pathDirectory);
        var onPath = Path.Combine(pathDirectory, "codex.exe");
        File.WriteAllText(onPath, "placeholder");

        Assert.Equal(onPath, AiQuota.CodexExecutable(_localAppData, onPath, null));
        Assert.Null(AiQuota.CodexExecutable(_localAppData, Path.Combine(pathDirectory, "absent.exe"), "C:\\Windows"));
        Assert.Equal(onPath, AiQuota.CodexExecutable(_localAppData, null, $".;other;\"{pathDirectory}\""));
        Assert.Equal(onPath, AiQuota.CodexExecutable(_localAppData, null, $".;{pathDirectory}"));
        Assert.Null(AiQuota.CodexExecutable(_localAppData, null, ".;relative\\tools;\\\\server\\share"));
        Assert.Null(AiQuota.CodexExecutable(_localAppData, null, null));

        var desktop = Path.Combine(_localAppData, @"Programs\OpenAI\Codex\bin");
        Directory.CreateDirectory(desktop);
        var installed = Path.Combine(desktop, "codex.exe");
        File.WriteAllText(installed, "placeholder");
        Assert.Equal(installed, AiQuota.CodexExecutable(_localAppData, null, "C:\\Windows"));
    }

    [Theory]
    [InlineData("C:\\dir", true)]
    [InlineData("C:/dir", true)]
    [InlineData("C:", false)]
    [InlineData("C:dir", false)]
    [InlineData("\\\\server\\share", false)]
    [InlineData("dir", false)]
    public void OnlyAbsoluteDrivePathsAreTrusted(string path, bool usable) =>
        Assert.Equal(usable, AiQuota.AbsoluteDrivePath(path));

    /// <summary>A read side that never has data, so only the deadline can end the wait.</summary>
    private sealed class IdleStream : Stream
    {
        public override bool CanRead => true;
        public override bool CanSeek => false;
        public override bool CanWrite => false;
        public override long Length => throw new NotSupportedException();
        public override long Position { get => throw new NotSupportedException(); set => throw new NotSupportedException(); }

        public override void Flush()
        {
        }

        public override int Read(byte[] buffer, int offset, int count) => throw new NotSupportedException();

        public override async Task<int> ReadAsync(byte[] buffer, int offset, int count, CancellationToken cancellationToken)
        {
            await Task.Delay(Timeout.InfiniteTimeSpan, cancellationToken);
            return 0;
        }

        public override long Seek(long offset, SeekOrigin origin) => throw new NotSupportedException();
        public override void SetLength(long value) => throw new NotSupportedException();
        public override void Write(byte[] buffer, int offset, int count) => throw new NotSupportedException();
    }
}
