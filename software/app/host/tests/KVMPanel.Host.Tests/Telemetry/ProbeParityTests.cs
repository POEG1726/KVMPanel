using System.Diagnostics;
using System.Globalization;
using System.Text;
using System.Text.Json;
using KVMPanel.Host.Core.Telemetry;

namespace KVMPanel.Host.Tests.Telemetry;

/// <summary>
/// Live, read-only parity of the "--once" probe against the C collector on this PC. Runs only with
/// KVMPANEL_LIVE=1; the old exe is found under build\pc-telemetry above the worktree (or KVMPANEL_OLD_EXE).
/// </summary>
[Collection("Live hardware")]
public class ProbeParityTests
{
    private sealed record Row(string Id, string Device, double? Value);

    [Fact]
    public void ProbeMatchesTheCCollector()
    {
        if (Environment.GetEnvironmentVariable("KVMPANEL_LIVE") != "1")
            return;
        var oldExe = Environment.GetEnvironmentVariable("KVMPANEL_OLD_EXE") ?? FindUp(Path.Combine("build", "pc-telemetry", "KVMPanelTelemetry.exe"));
        Assert.True(oldExe != null && File.Exists(oldExe), "KVMPanelTelemetry.exe not found");
        var oldDir = Path.GetDirectoryName(oldExe)!;
        // The PawnIO modules are not in the repo; copy them next to the test assembly like the user does for the exe.
        foreach (var module in Directory.GetFiles(oldDir, "*.bin"))
            File.Copy(module, Path.Combine(AppContext.BaseDirectory, Path.GetFileName(module)), true);

        var outDir = Path.Combine(FindUp("software") is { } software ? Path.GetDirectoryName(software)! : AppContext.BaseDirectory,
                                  "build", "telemetry-parity");
        Directory.CreateDirectory(outDir);

        // Old, new, old: dynamic readings (GPU P-states) may change between runs, so a new value may match either old run.
        RunOld(oldExe, Path.Combine(outDir, "old.json"));
        var writer = new StringWriter();
        Assert.Equal(0, Probe.Run(writer));
        File.WriteAllText(Path.Combine(outDir, "new.json"), writer.ToString(), new UTF8Encoding(false));
        RunOld(oldExe, Path.Combine(outDir, "old-after.json"));

        var (oldHeader, oldRows) = Parse(File.ReadAllText(Path.Combine(outDir, "old.json")));
        var (_, afterRows) = Parse(File.ReadAllText(Path.Combine(outDir, "old-after.json")));
        var (newHeader, newRows) = Parse(writer.ToString());
        var report = Compare(oldHeader, oldRows, afterRows, newHeader, newRows, out int problems);
        File.WriteAllText(Path.Combine(outDir, "comparison.txt"), report, new UTF8Encoding(false));
        Assert.True(problems == 0, report);
    }

    private static void RunOld(string exe, string path)
    {
        var start = new ProcessStartInfo(exe, "--once")
        {
            RedirectStandardOutput = true,
            UseShellExecute = false,
            StandardOutputEncoding = Encoding.UTF8,
        };
        using var process = Process.Start(start)!;
        var text = process.StandardOutput.ReadToEnd();
        process.WaitForExit();
        File.WriteAllText(path, text, new UTF8Encoding(false));
    }

    private static string? FindUp(string relative)
    {
        for (var dir = new DirectoryInfo(AppContext.BaseDirectory); dir != null; dir = dir.Parent)
        {
            var path = Path.Combine(dir.FullName, relative);
            if (File.Exists(path) || Directory.Exists(path))
                return path;
        }
        return null;
    }

    private static (string Header, List<Row> Rows) Parse(string json)
    {
        using var document = JsonDocument.Parse(json);
        var root = document.RootElement;
        var header = $"hotspot_devices={root.GetProperty("hotspot_devices")} " +
                     $"memory_junction_devices={root.GetProperty("memory_junction_devices")} " +
                     $"hotspot_access_denied={root.GetProperty("hotspot_access_denied")} " +
                     $"ryzen_access_denied={root.GetProperty("ryzen_access_denied")}";
        var rows = new List<Row>();
        foreach (var metric in root.GetProperty("metrics").EnumerateArray())
        {
            var value = metric.GetProperty("value");
            rows.Add(new Row(metric.GetProperty("id").GetString()!, metric.GetProperty("device").GetString()!,
                             value.ValueKind == JsonValueKind.Null ? null : value.GetDouble()));
        }
        return (header, rows);
    }

    private enum Kind { Skip, Temperature, Clock, Static }

    private static Kind Classify(string id)
    {
        string field = id[(id.LastIndexOf('.') + 1)..];
        if (id.StartsWith("mem.dimm.", StringComparison.Ordinal) ||
            field is "temp" or "tctl" or "mem_junction" or "hotspot" or "mem_temp")
            return Kind.Temperature;
        if (field is "clock" or "mem_clock" or "fclk" or "uclk" or "mclk" or "bclk" or "ratio")
            return Kind.Clock;
        if (field is "link" or "physical" or "rx_link" or "tx_link" or "vram_total" or "power_limit" ||
            id == "mem.total")
            return Kind.Static;
        return Kind.Skip;
    }

    private static string Compare(string oldHeader, List<Row> oldRows, List<Row> afterRows, string newHeader, List<Row> newRows,
                                  out int problems)
    {
        var text = new StringBuilder();
        problems = 0;
        var oldMap = oldRows.ToDictionary(r => r.Id);
        var newMap = newRows.ToDictionary(r => r.Id);
        var afterMap = afterRows.ToDictionary(r => r.Id);
        text.AppendLine($"old: {oldRows.Count} metrics, {oldHeader}");
        text.AppendLine($"new: {newRows.Count} metrics, {newHeader}");
        if (oldHeader != newHeader)
        {
            ++problems;
            text.AppendLine("HEADER MISMATCH");
        }
        foreach (var row in oldRows.Where(r => !newMap.ContainsKey(r.Id)))
        {
            ++problems;
            text.AppendLine($"only old: {row.Id} ({row.Device})");
        }
        foreach (var row in newRows.Where(r => !oldMap.ContainsKey(r.Id)))
        {
            ++problems;
            text.AppendLine($"only new: {row.Id} ({row.Device})");
        }
        bool sameOrder = oldRows.Select(r => r.Id).SequenceEqual(newRows.Select(r => r.Id));
        text.AppendLine($"same id order: {sameOrder}");
        int compared = 0;
        foreach (var row in oldRows)
        {
            if (!newMap.TryGetValue(row.Id, out var other))
                continue;
            if (row.Device != other.Device)
            {
                ++problems;
                text.AppendLine($"label: {row.Id} old \"{row.Device}\" new \"{other.Device}\"");
            }
            var kind = Classify(row.Id);
            if (kind == Kind.Skip)
                continue;
            ++compared;
            var after = afterMap.GetValueOrDefault(row.Id);
            bool Close(double? a, double? b) => a.HasValue == b.HasValue && (a is not { } x || b is not { } y || kind switch
            {
                Kind.Temperature => Math.Abs(x - y) <= 3,
                Kind.Clock => Math.Abs(x - y) <= 0.05 * Math.Max(Math.Abs(x), Math.Abs(y)),
                _ => Math.Abs(x - y) <= 1e-3 * Math.Max(Math.Abs(x), Math.Abs(y)),
            });
            if (!Close(row.Value, other.Value) && !Close(after?.Value, other.Value))
            {
                ++problems;
                text.AppendLine($"value ({kind}): {row.Id} old {Show(row.Value)}/{Show(after?.Value)} new {Show(other.Value)}");
            }
        }
        text.AppendLine($"compared values: {compared} (temperatures ±3 °C, clocks ±5 %, static ±0.1 %; loads and throughput skipped)");
        text.AppendLine($"problems: {problems}");
        return text.ToString();
    }

    private static string Show(double? value) =>
        value.HasValue ? value.Value.ToString("G10", CultureInfo.InvariantCulture) : "null";
}
