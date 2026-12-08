// Port of the fixture checks in pc-telemetry local_llm_test.c.

using System.Text.Json.Nodes;
using KVMPanel.Host.Core.Services;

namespace KVMPanel.Host.Tests.Services;

public class LocalLlmTests
{
    private const string Loaded =
        "{\"status\":\"ok\",\"max_context\":262144,\"model\":\"Qwen\",\"loaded\":true,\"loading\":false}";
    private const string Generating =
        "{\"engine\":{\"context\":262144,\"expert_slots\":6000,\"expert_total\":24576}," +
        "\"best\":{\"decode\":{\"tok_s\":267.9}}," +
        "\"experts_map\":{\"tier\":[0,2,2,1],\"recent\":[0,8,400,1],\"routed\":[3,0,2,1]}," +
        "\"live\":{\"state\":\"generating\",\"queued\":1,\"phase\":\"thinking\"," +
        "\"slots\":{\"total\":4,\"active\":2},\"prompt_tokens\":1000,\"generated\":24,\"tok_s\":128.74," +
        "\"prefill_tok_s_mean\":93.6},\"requests\":[" +
        "{\"slot\":0,\"prompt_tokens\":2000,\"reused\":1990,\"prompt_ms\":10,\"decode_tok_s\":80.3,\"ttft_s\":0.38," +
        "\"hit_rate\":0.8,\"pcie_share\":0.1}," +
        "{\"slot\":2,\"prompt_tokens\":30000,\"reused\":4000,\"prompt_ms\":2600,\"decode_tok_s\":70,\"output_tokens\":389}]," +
        "\"history\":{\"tok_s\":[1,2,3]},\"models\":[{\"status\":{\"value\":\"loaded\"},\"asleep\":false}]}";

    /* slot 0 decoding, slot 1 reading, slot 2 idle after a request, slot 3 never used, slot 4 past the limit */
    private const string Slots =
        "[{\"id\":0,\"is_processing\":true,\"state\":\"decode\",\"api\":\"openai\",\"tok_s\":128.44,\"generated\":24," +
        "\"ctx_used\":1024,\"n_ctx\":262144}," +
        "{\"id\":1,\"is_processing\":true,\"state\":\"prefill\",\"api\":\"anthropic\",\"tok_s\":0,\"prompt_tokens\":3000," +
        "\"prefill_done\":1000,\"generated\":0,\"ctx_used\":1000,\"n_ctx\":262144}," +
        "{\"id\":2,\"is_processing\":false,\"state\":\"idle\",\"api\":null,\"tok_s\":0,\"generated\":0,\"ctx_used\":0," +
        "\"n_ctx\":262144}," +
        "{\"id\":3,\"is_processing\":false,\"state\":\"idle\",\"ctx_used\":0,\"n_ctx\":262144}," +
        "{\"id\":4,\"is_processing\":false}]";

    private static JsonObject CardWithSlots(string? health, string? metrics, string? slots) =>
        LocalLlm.Build(Parse(health), Parse(metrics), Parse(slots), new LocalLlmHost(true, 42.04, "Qwen\tNext"));

    private static JsonObject CardFrom(string? health, string? metrics) => CardWithSlots(health, metrics, null);

    private static JsonNode? Parse(string? json) => json is null ? null : JsonNode.Parse(json);

    private static double Num(JsonObject? card, string key) => card![key]!.GetValue<double>();

    private static string TextOf(JsonObject? card, string key) => card?[key]?.GetValue<string>() ?? "";

    private static bool IsNull(JsonObject? card, string key) => card is null || card[key] is null;

    private static int Count(JsonObject? card, string key) => (card?[key] as JsonArray)?.Count ?? -1;

    [Fact]
    public void OfflineWithoutHealth()
    {
        var card = CardFrom(null, null);
        Assert.Equal("offline", TextOf(card, "state"));
        Assert.True(card["can_start"]!.GetValue<bool>());
        Assert.Equal(42, Num(card, "load_s"));
        Assert.Equal("Qwen Next", TextOf(card, "next_model"));
        Assert.True(IsNull(card, "decode_tok_s"));
        Assert.True(IsNull(card, "model"));
        Assert.Equal(0, Count(card, "decode_history"));
    }

    [Fact]
    public void UnloadedWhenBasaltHasNoModel() =>
        Assert.Equal("unloaded", TextOf(CardFrom("{\"loaded\":false,\"loading\":false,\"model\":null}", null), "state"));

    [Fact]
    public void LoadingPercent()
    {
        var card = CardFrom("{\"loaded\":false,\"loading\":true,\"percent\":42.25,\"model\":\"Qwen\"}", null);
        Assert.Equal("loading", TextOf(card, "state"));
        Assert.Equal(42.3, Num(card, "load_percent"));
    }

    [Fact]
    public void GeneratingCard()
    {
        var card = CardWithSlots(Loaded, Generating, Slots);
        Assert.Equal("generating", TextOf(card, "state"));
        Assert.Equal(128.7, Num(card, "decode_tok_s"));
        Assert.True(card["decode_live"]!.GetValue<bool>());
        /* not reading, so prefill falls back to the newest request with >= 512 new tokens: 26000 / 2.6 s */
        Assert.Equal(10000, Num(card, "prefill_tok_s"));
        Assert.False(card["prefill_live"]!.GetValue<bool>());
        Assert.Equal(0.4, Num(card, "ttft_s"));
        Assert.Equal(2, Num(card, "slots_active"));
        Assert.Equal(4, Num(card, "slots_total"));
        Assert.Equal(1, Num(card, "queued"));
        Assert.Equal(1024, Num(card, "context_tokens"));
        Assert.Equal(262144, Num(card, "context_max"));
        Assert.Equal(3, Count(card, "decode_history"));
        Assert.True(IsNull(card, "phase"), "phase only with one running slot");
        Assert.Equal(267.9, Num(card, "best_decode_tok_s"));
    }

    [Fact]
    public void SlotsReportStateRateAndContext()
    {
        var card = CardWithSlots(Loaded, Generating, Slots);
        var slots = (JsonArray)card["slots"]!;
        var slot0 = (JsonObject)slots[0]!;
        var slot1 = (JsonObject)slots[1]!;
        var slot2 = (JsonObject)slots[2]!;
        var slot3 = (JsonObject)slots[3]!;
        Assert.Equal(4, slots.Count);
        Assert.Equal("decoding", TextOf(slot0, "state"));
        Assert.Equal(128.4, Num(slot0, "tok_s"));
        Assert.True(slot0["tok_s_live"]!.GetValue<bool>());
        Assert.Equal(1024, Num(slot0, "ctx_used"));
        Assert.Equal(262144, Num(slot0, "n_ctx"));
        /* slot 1 has no request of its own yet; reading is not a decode rate */
        Assert.Equal("reading", TextOf(slot1, "state"));
        Assert.True(IsNull(slot1, "tok_s"));
        Assert.False(slot1["tok_s_live"]!.GetValue<bool>());
        Assert.Equal("idle", TextOf(slot2, "state"));
        Assert.Equal(70, Num(slot2, "tok_s"));
        Assert.False(slot2["tok_s_live"]!.GetValue<bool>());
        Assert.True(IsNull(slot3, "tok_s"));
        Assert.Equal(0, Num(slot3, "ctx_used"));
    }

    [Fact]
    public void ExpertSplitAndMap()
    {
        var card = CardWithSlots(Loaded, Generating, Slots);
        var experts = (JsonObject)card["experts"]!;
        /* vram = 0.8 * 0.9, cpu = 0.2 * 0.9; tier 2 with a lookup gets +4, VRAM and peer never do */
        Assert.Equal(72, Num(experts, "vram"));
        Assert.Equal(10, Num(experts, "peer"));
        Assert.Equal(18, Num(experts, "cpu"));
        Assert.True(IsNull(experts, "ssd"));
        Assert.Equal(6000, Num(experts, "held"));
        Assert.Equal("0261", experts["cells"]!.GetValue<string>());
        Assert.Equal("0691", experts["heat"]!.GetValue<string>());
    }

    [Fact]
    public void AsleepHidesSpeeds()
    {
        var card = CardFrom(Loaded, "{\"live\":{\"state\":\"idle\"},\"requests\":[{\"decode_tok_s\":55}],"
                                    + "\"models\":[{\"status\":{\"value\":\"loaded\"},\"asleep\":true}]}");
        Assert.Equal("asleep", TextOf(card, "state"));
        Assert.True(IsNull(card, "decode_tok_s"));
    }

    [Fact]
    public void UnknownStateFallsBackToIdleWithLastDecode()
    {
        var card = CardFrom(Loaded, "{\"live\":{\"state\":\"Weird State!\",\"tok_s\":9},\"requests\":[{\"decode_tok_s\":55}]}");
        Assert.Equal("idle", TextOf(card, "state"));
        Assert.Equal(55, Num(card, "decode_tok_s"));
        Assert.False(card["decode_live"]!.GetValue<bool>());
    }

    [Fact]
    public void PhaseWithOneSlotAndNoExpertsWithoutTotals()
    {
        var card = CardFrom(Loaded,
            "{\"live\":{\"state\":\"generating\",\"phase\":\"answering\",\"slots\":{\"active\":1}}}");
        Assert.Equal("answering", card["phase"]!.GetValue<string>());
        Assert.True(IsNull(card, "experts"));
    }

    [Fact]
    public void LivePrefill()
    {
        var card = CardFrom(Loaded, "{\"live\":{\"state\":\"reading\",\"prefill_tok_s_mean\":950.04}}");
        Assert.Equal(950, Num(card, "prefill_tok_s"));
        Assert.True(card["prefill_live"]!.GetValue<bool>());
    }

    [Fact]
    public void StateNameKeepsOnlyLowercaseBasaltNames()
    {
        Assert.Equal("idle", LocalLlm.StateName("idle"));
        Assert.Equal("idle", LocalLlm.StateName("Idle"));
        Assert.Equal("idle", LocalLlm.StateName(""));
        Assert.Equal("idle", LocalLlm.StateName(null));
        Assert.Equal("idle", LocalLlm.StateName("generating2"));
        Assert.Equal("idle", LocalLlm.StateName("decoding!"));
        Assert.Equal("waiting_for_slot", LocalLlm.StateName("waiting_for_slot"));
        Assert.Equal("idle", LocalLlm.StateName(new string('a', 25))); /* longer than 24 characters */
        Assert.Equal(new string('a', 24), LocalLlm.StateName(new string('a', 24)));
    }

    [Fact]
    public void NextModelIsSanitisedToPrintableAscii()
    {
        var card = LocalLlm.Build(null, null, null,
            new LocalLlmHost(false, double.NaN, "中文 model\x1f name"));
        /* each non-printable byte becomes a space, as C's add_text did */
        Assert.Equal("       model  name", TextOf(card, "next_model"));
        Assert.False(card["can_start"]!.GetValue<bool>());
        Assert.True(IsNull(card, "load_s"));
    }

    [Fact]
    public void LongNextModelIsCutToTheNameLimit()
    {
        var card = LocalLlm.Build(null, null, null, new LocalLlmHost(false, double.NaN, new string('m', 200)));
        Assert.Equal(new string('m', 128), TextOf(card, "next_model"));
    }

    [Fact]
    public void ExpertsUseResidentTotalsAndSpillShares()
    {
        /* everything resident: the vram share is certain, and the SSD tier never shows a share without a spill */
        var metrics = JsonNode.Parse(
            "{\"engine\":{\"expert_slots\":100,\"expert_total\":100},\"experts_map\":{\"tier\":[3,0]},\"live\":{}}");
        var last = JsonNode.Parse("{\"ssd_share\":0.25,\"pcie_share\":0}");
        var card = new JsonObject();
        LocalLlm.AddExperts(card, metrics, last);
        var experts = (JsonObject)card["experts"]!;
        Assert.Equal(100, Num(experts, "vram"));
        Assert.Equal(0, Num(experts, "cpu"));
        Assert.True(IsNull(experts, "ssd"));
        Assert.Equal("30", experts["cells"]!.GetValue<string>());
    }

    [Fact]
    public void SpilledExpertsReportTheSsdShare()
    {
        var metrics = JsonNode.Parse(
            "{\"engine\":{\"expert_slots\":10,\"expert_total\":100,\"spill\":{}},\"experts_map\":{\"tier\":[2,3]}," +
            "\"live\":{}}");
        var last = JsonNode.Parse("{\"hit_rate\":0.5,\"ssd_share\":0.2,\"pcie_share\":0.1}");
        var card = new JsonObject();
        LocalLlm.AddExperts(card, metrics, last);
        var experts = (JsonObject)card["experts"]!;
        /* vram = 0.5 * 0.9, cpu = 0.5 * 0.9 - 0.2, both as percentages */
        Assert.Equal(45, Num(experts, "vram"));
        Assert.Equal(25, Num(experts, "cpu"));
        Assert.Equal(20, Num(experts, "ssd"));
        Assert.Equal(10, Num(experts, "held"));
        Assert.Equal(100, Num(experts, "total"));
    }

    [Fact]
    public void SlotLastFallsBackToTheFirstSlot()
    {
        var requests = JsonNode.Parse("[{\"slot\":2,\"decode_tok_s\":1},{\"decode_tok_s\":2}]");
        Assert.Same(requests![0]!, LocalLlm.SlotLast(requests, 2)!);
        Assert.Same(requests[1]!, LocalLlm.SlotLast(requests, 0)!);
        Assert.Null(LocalLlm.SlotLast(requests, 1));
        /* an id-less request belongs to slot 0 (Basalt's own rule) */
        Assert.Same(requests[1]!, LocalLlm.SlotLast(requests, null)!);
    }

    [Fact]
    public void ModelAsleepNeedsASleepingModel()
    {
        Assert.False(LocalLlm.ModelAsleep(null));
        Assert.False(LocalLlm.ModelAsleep(JsonNode.Parse("{\"models\":[]}")));
        Assert.True(LocalLlm.ModelAsleep(JsonNode.Parse("{\"models\":[{\"status\":{\"value\":\"loaded\"},\"asleep\":true}]}")));
        Assert.False(LocalLlm.ModelAsleep(JsonNode.Parse("{\"models\":[{\"status\":{\"value\":\"loading\"}}]}")));
    }

    [Fact]
    public void SplitBaseUrlKeepsTheConfiguredPathWithoutTrailingSlashes()
    {
        Assert.Equal("http://127.0.0.1:8080", LocalLlm.SplitBaseUrl("http://127.0.0.1:8080"));
        Assert.Equal("http://127.0.0.1:8080/basalt", LocalLlm.SplitBaseUrl("http://127.0.0.1:8080/basalt//"));
        Assert.Equal("https://host:9443/api", LocalLlm.SplitBaseUrl("https://host:9443/api"));
        Assert.Null(LocalLlm.SplitBaseUrl("not a url"));
        Assert.Null(LocalLlm.SplitBaseUrl("ftp://host/"));
    }
    [Fact]
    public void StopReturnsPromptlyWhenBasaltIsUnreachable()
    {
        var llm = new LocalLlm { AddressOverride = "http://127.0.0.1:1" };
        Assert.True(llm.Start());
        Thread.Sleep(300);
        var clock = System.Diagnostics.Stopwatch.StartNew();
        llm.Stop();
        Assert.True(clock.ElapsedMilliseconds < 2000, $"Stop took {clock.ElapsedMilliseconds} ms");
        Assert.Null(llm.Snapshot());
    }

    [Fact]
    public void StopCancelsARequestThatGetsNoReply()
    {
        // A server that accepts and never answers: Stop must not wait for the 800 ms request timeout.
        var listener = new System.Net.Sockets.TcpListener(System.Net.IPAddress.Loopback, 0);
        listener.Start();
        try
        {
            int port = ((System.Net.IPEndPoint)listener.LocalEndpoint).Port;
            var accepted = new List<System.Net.Sockets.TcpClient>();
            var acceptor = Task.Run(async () =>
            {
                try { while (true) accepted.Add(await listener.AcceptTcpClientAsync()); }
                catch (Exception e) when (e is System.Net.Sockets.SocketException or ObjectDisposedException) { }
            });
            var llm = new LocalLlm { AddressOverride = $"http://127.0.0.1:{port}" };
            Assert.True(llm.Start());
            Thread.Sleep(200);
            var clock = System.Diagnostics.Stopwatch.StartNew();
            llm.Stop();
            Assert.True(clock.ElapsedMilliseconds < 600, $"Stop took {clock.ElapsedMilliseconds} ms");
            foreach (var client in accepted.ToArray())
                client.Dispose();
        }
        finally
        {
            listener.Stop();
        }
    }
}
