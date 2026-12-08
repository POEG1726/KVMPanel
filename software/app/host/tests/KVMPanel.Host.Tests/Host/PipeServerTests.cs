using System.IO.Pipes;
using System.Text;
using System.Text.Json;
using KVMPanel.Host.Contracts;
using KVMPanel.Host.Core.Pipe;

namespace KVMPanel.Host.Tests.Host;

public class PipeServerTests
{
    private sealed class Echo : IPipeHandler
    {
        public Task<JsonElement?> HandleAsync(string method, JsonElement? parameters, CancellationToken ct) =>
            method switch
            {
                "echo" => Task.FromResult<JsonElement?>(parameters),
                "slow" => Task.Delay(300, ct).ContinueWith(_ => (JsonElement?)JsonDocument.Parse("\"late\"").RootElement, ct),
                _ => throw new PipeException(PipeProtocol.Errors.UnknownMethod, "未知请求。"),
            };
    }

    [Fact]
    public async Task GreetsThenAnswersRequestsByIdEvenOutOfOrder()
    {
        var name = "kvmpanel-test-" + Guid.NewGuid().ToString("N");
        var hello = new PipeEvent(PipeProtocol.Events.Status, JsonDocument.Parse("{\"x\":1}").RootElement);
        using var server = new PipeServer(new Echo(), name, () => hello);
        var running = server.RunAsync();

        await using var client = new NamedPipeClientStream(".", name, PipeDirection.InOut, PipeOptions.Asynchronous);
        await client.ConnectAsync(3000);
        using var reader = new StreamReader(client, Encoding.UTF8, false, leaveOpen: true);
        await using var writer = new StreamWriter(client, new UTF8Encoding(false), leaveOpen: true) { AutoFlush = true };

        Assert.Equal("{\"event\":\"status\",\"data\":{\"x\":1}}", await reader.ReadLineAsync());
        await writer.WriteLineAsync("{\"id\":1,\"method\":\"slow\"}");
        await writer.WriteLineAsync("{\"id\":2,\"method\":\"echo\",\"params\":{\"a\":\"b\"}}");
        await writer.WriteLineAsync("{\"id\":3,\"method\":\"nope\"}");
        var lines = new[] { await reader.ReadLineAsync(), await reader.ReadLineAsync(), await reader.ReadLineAsync() };
        Assert.Contains("{\"id\":2,\"ok\":true,\"result\":{\"a\":\"b\"},\"error\":null,\"message\":null}", lines);
        var failed = JsonSerializer.Deserialize(lines.Single(l => l!.StartsWith("{\"id\":3,", StringComparison.Ordinal))!,
                                                ContractsJsonContext.Default.PipeResponse)!;
        Assert.Equal((false, "unknown_method", "未知请求。"), (failed.Ok, failed.Error, failed.Message));
        Assert.Equal("{\"id\":1,\"ok\":true,\"result\":\"late\",\"error\":null,\"message\":null}", lines[2]);

        server.Broadcast(new PipeEvent("update", JsonDocument.Parse("2").RootElement));
        Assert.Equal("{\"event\":\"update\",\"data\":2}", await reader.ReadLineAsync());
        server.Dispose();
        await running;
    }
}
