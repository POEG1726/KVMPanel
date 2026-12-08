// Port of pc-telemetry metrics.c and the Sample part of telemetry.h.

using System.Text;

namespace KVMPanel.Host.Core.Telemetry;

/// <summary>Collection groups; the values are the registry "Groups" bits and the USB announcement bits.</summary>
[Flags]
public enum Groups : uint
{
    None = 0,
    Cpu = 1,
    Memory = 2,
    Gpu = 4,
    Junction = 8,
    Network = 16,
    Storage = 32,
    Tuning = 64,
    Hotspot = 128,
    All = 255,
    /// <summary>Probe only: read every PMIC rail, not just the ones shown.</summary>
    ProbeAllPmicRails = 256,
}

public static class TelemetryLimits
{
    public const int MinInterval = 250, MaxInterval = 60000, DefaultInterval = 1000;
    public const int MaxMetrics = 768;
    /// <summary>Bytes including the C terminator: an id is at most 47 ASCII characters.</summary>
    public const int IdSize = 48;
    /// <summary>Bytes including the C terminator: a label is at most 103 UTF-8 bytes.</summary>
    public const int LabelSize = 104;
}

public sealed class Metric
{
    public string Id { get; }
    public string Label { get; internal set; } = "";
    public double Value { get; internal set; } = double.NaN;
    public uint LastSeen { get; internal set; }

    public Metric(string id) => Id = id;

    internal Metric Copy() => new(Id) { Label = Label, Value = Value, LastSeen = LastSeen };
}

/// <summary>One reading cycle. Ids keep their slot (and order) across cycles until their device is gone.</summary>
public sealed class Sample
{
    private readonly List<Metric> metrics = [];
    private readonly Dictionary<string, int> slots = new(StringComparer.Ordinal);

    public IReadOnlyList<Metric> Metrics => metrics;
    public int Count => metrics.Count;
    public uint Available { get; private set; }
    public uint Sequence { get; private set; }
    /// <summary>Device kinds whose enumeration succeeded this cycle (GPU, NETWORK, STORAGE bits).</summary>
    public Groups DeviceScan { get; set; }
    public uint Junctions { get; private set; }
    public uint Hotspots { get; private set; }
    public bool HotspotAccessDenied { get; set; }
    public bool RyzenAccessDenied { get; set; }

    /// <summary>FNV-1a 64 of an OS-provided identity, for a compact, stable USB key.</summary>
    public static ulong Identity(ReadOnlySpan<byte> data)
    {
        ulong hash = 14695981039346656037UL;
        foreach (var b in data)
        {
            hash ^= b;
            hash *= 1099511628211UL;
        }
        return hash;
    }

    /// <summary>Clear prior readings before polling, keeping ids and labels for missing rows.</summary>
    public void Begin(bool reset)
    {
        if (reset)
        {
            metrics.Clear();
            slots.Clear();
        }
        ++Sequence;
        DeviceScan = Groups.None;
        Available = Junctions = Hotspots = 0;
        foreach (var metric in metrics)
            metric.Value = double.NaN;
    }

    /// <summary>Retire dynamic ids only after a successful scan no longer finds their device.</summary>
    public void End()
    {
        var kept = new List<Metric>(metrics.Count);
        foreach (var metric in metrics)
        {
            var id = metric.Id;
            bool absent = ((DeviceScan & Groups.Gpu) != 0 && id.StartsWith("gpu.", StringComparison.Ordinal) &&
                           id.IndexOf('.', 4) == 20) ||
                          ((DeviceScan & Groups.Network) != 0 && id.StartsWith("net.", StringComparison.Ordinal)) ||
                          ((DeviceScan & Groups.Storage) != 0 && id.StartsWith("disk.", StringComparison.Ordinal));
            if (absent && Sequence - metric.LastSeen >= 2)
                continue;
            kept.Add(metric);
        }
        if (kept.Count == metrics.Count)
            return;
        metrics.Clear();
        slots.Clear();
        foreach (var metric in kept)
        {
            slots[metric.Id] = metrics.Count;
            metrics.Add(metric);
        }
    }

    /// <summary>Store a reading under a stable id. A non-finite value means unavailable; the first finite value in a cycle wins.</summary>
    public void Put(string id, string? label, double value)
    {
        if (id.Length >= TelemetryLimits.IdSize)
            return;
        if (!slots.TryGetValue(id, out var slot))
        {
            if (metrics.Count == TelemetryLimits.MaxMetrics)
                return;
            slot = metrics.Count;
            slots[id] = slot;
            metrics.Add(new Metric(id));
        }
        var metric = metrics[slot];
        metric.LastSeen = Sequence;
        if (!string.IsNullOrEmpty(label))
            metric.Label = TruncateUtf8(label, TelemetryLimits.LabelSize - 1);
        if (!double.IsFinite(value) || double.IsFinite(metric.Value))
            return;
        metric.Value = value;
        ++Available;
        if (id.Contains(".mem_junction", StringComparison.Ordinal) && id != "gpu.mem_junction")
            ++Junctions;
        if (id.Contains(".hotspot", StringComparison.Ordinal))
            ++Hotspots;
    }

    /// <summary>Refresh the inventory even when an enumerated device yields no sensor readings.</summary>
    public void DeviceSeen(string kind, ulong device)
    {
        var prefix = $"{kind}.{device:x16}.";
        if (prefix.Length >= TelemetryLimits.IdSize)
            return;
        foreach (var metric in metrics)
        {
            if (metric.Id.StartsWith(prefix, StringComparison.Ordinal))
                metric.LastSeen = Sequence;
        }
    }

    /// <summary>A per-device reading: id "kind.%016x.field", label cut to 33 UTF-16 units like the C collector.</summary>
    public void DeviceMetric(string kind, ulong device, string field, string? label, double value)
    {
        var id = $"{kind}.{device:x16}.{field}";
        if (id.Length > TelemetryLimits.IdSize - 1)
            id = id[..(TelemetryLimits.IdSize - 1)];
        string shortLabel = "";
        if (!string.IsNullOrEmpty(label))
        {
            shortLabel = label.Length > 33 ? label[..33] : label;
            if (shortLabel.Length > 0 && char.IsHighSurrogate(shortLabel[^1]))
                shortLabel = shortLabel[..^1];
        }
        Put(id, shortLabel, value);
    }

    /// <summary>Copy the ids, labels and values (what the USB thread sends), as the C collector's memcpy of the metric array.</summary>
    public void CopyMetricsFrom(Sample other)
    {
        metrics.Clear();
        slots.Clear();
        foreach (var metric in other.metrics)
        {
            slots[metric.Id] = metrics.Count;
            metrics.Add(metric.Copy());
        }
    }

    /// <summary>The longest prefix of <paramref name="text"/> whose UTF-8 form fits in <paramref name="maxBytes"/>.</summary>
    internal static string TruncateUtf8(string text, int maxBytes)
    {
        if (Encoding.UTF8.GetByteCount(text) <= maxBytes)
            return text;
        int bytes = 0, end = 0;
        while (end < text.Length)
        {
            int width = char.IsSurrogatePair(text, end) ? 2 : 1;
            int size = Encoding.UTF8.GetByteCount(text.AsSpan(end, width));
            if (bytes + size > maxBytes)
                break;
            bytes += size;
            end += width;
        }
        return text[..end];
    }
}
