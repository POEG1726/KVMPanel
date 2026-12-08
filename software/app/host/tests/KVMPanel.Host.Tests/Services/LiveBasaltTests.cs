// The --live check of pc-telemetry local_llm_test.c: poll the Basalt server on this PC and print its card.
// Set KVMPANEL_LIVE=1 to run it; KVMPANEL_LIVE_OUT optionally names a file for the printed card. It never sends
// the start or load request, so it cannot change what Basalt has loaded.

using System.Text.Json;
using KVMPanel.Host.Core.Services;

namespace KVMPanel.Host.Tests.Services;

public class LiveBasaltTests
{
    [Fact]
    public void CardFromTheRunningServer()
    {
        if (Environment.GetEnvironmentVariable("KVMPANEL_LIVE") != "1")
            return;
        var llm = new LocalLlm();
        Assert.True(llm.Start());
        Thread.Sleep(3000);
        var card = llm.Snapshot();
        var models = llm.Models();
        llm.Stop();
        Assert.NotNull(card);

        var text = card!.ToJsonString(new JsonSerializerOptions { WriteIndented = true });
        Console.WriteLine(text);
        Console.WriteLine($"models: {string.Join(", ", models)}");
        var output = Environment.GetEnvironmentVariable("KVMPANEL_LIVE_OUT");
        if (!string.IsNullOrEmpty(output))
            File.WriteAllText(output, text + Environment.NewLine + "models: " + string.Join(", ", models));
    }
}
