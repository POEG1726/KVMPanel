// Shared card-document helpers for the services ported from pc-telemetry (cJSON in C).

using System.Globalization;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace KVMPanel.Host.Core.Services;

/// <summary>Builds and reads the card documents the way the C services did with cJSON: NaN is null, numbers keep one decimal.</summary>
internal static class JsonCard
{
    /// <summary>C's round(): half away from zero.</summary>
    internal static double Round(double value) => Math.Round(value, MidpointRounding.AwayFromZero);

    /// <summary>A rate as the cards show it: one decimal, or null when unavailable.</summary>
    internal static void AddRate(JsonObject card, string key, double? value) =>
        card[key] = value is { } v ? JsonValue.Create(Round(v * 10) / 10) : null;

    /// <summary>A whole count, or null. Values at or above 2^53 are past what a card may carry.</summary>
    internal static void AddCount(JsonObject card, string key, double? value) =>
        card[key] = value is { } v && v < 9007199254740992.0 ? JsonValue.Create(Math.Floor(v)) : null;

    /// <summary>The newest samples of one history series, 0 for gaps; an empty array when the series is absent.</summary>
    internal static void AddHistory(JsonObject card, string key, JsonNode? samples, int limit)
    {
        var history = new JsonArray();
        card[key] = history;
        if (samples is not JsonArray list)
            return;
        for (int i = Math.Max(0, list.Count - limit); i < list.Count; ++i)
        {
            double? sample = Finite(list[i]);
            history.Add((JsonNode?)JsonValue.Create(sample is { } s && s > 0 ? Round(s * 10) / 10 : 0));
        }
    }

    /// <summary>Printable ASCII only, at most <paramref name="limit"/> (≤ 128) bytes; null when nothing is left.</summary>
    internal static void AddText(JsonObject card, string key, string? value, int limit)
    {
        if (string.IsNullOrEmpty(value))
        {
            card[key] = null;
            return;
        }
        /* C walked the UTF-8 bytes, so one multi-byte character becomes as many spaces as it has bytes. */
        var bytes = Encoding.UTF8.GetBytes(value!);
        int length = Math.Min(Math.Min(bytes.Length, limit), 128);
        var text = new StringBuilder(length);
        for (int i = 0; i < length; ++i)
            text.Append(bytes[i] >= 0x20 && bytes[i] < 0x7f ? (char)bytes[i] : ' ');
        card[key] = text.Length > 0 ? text.ToString() : null;
    }

    /// <summary>An object member, case sensitive; null when this is not an object or the key is absent.</summary>
    internal static JsonNode? Member(JsonNode? node, string key) => (node as JsonObject)?[key];

    /// <summary>A member as a finite number; null for anything else (C's number()).</summary>
    internal static double? Number(JsonNode? node, string key) => Finite(Member(node, key));

    /// <summary>The node itself as a finite number; null for anything else.</summary>
    internal static double? Finite(JsonNode? node)
    {
        if (node is null || node.GetValueKind() != JsonValueKind.Number)
            return null;
        return double.TryParse(node.ToJsonString(), NumberStyles.Float, CultureInfo.InvariantCulture, out var value) &&
               double.IsFinite(value)
            ? value
            : null;
    }

    /// <summary>The node itself as a string; null for anything else (C's cJSON_GetStringValue).</summary>
    internal static string? Text(JsonNode? node) =>
        node?.GetValueKind() == JsonValueKind.String ? node!.GetValue<string>() : null;

    /// <summary>JSON true, and nothing else (C's cJSON_IsTrue).</summary>
    internal static bool IsTrue(JsonNode? node) => node?.GetValueKind() == JsonValueKind.True;

    /// <summary>JSON false, and nothing else (C's cJSON_IsFalse).</summary>
    internal static bool IsFalse(JsonNode? node) => node?.GetValueKind() == JsonValueKind.False;

    /// <summary>One array element; null when this is not an array or the index is past its end.</summary>
    internal static JsonNode? Item(JsonNode? node, int index)
    {
        var array = node as JsonArray;
        return array is not null && index >= 0 && index < array.Count ? array[index] : null;
    }

    /// <summary>An owned copy of a document, as cJSON_Duplicate was for the snapshot callers.</summary>
    internal static JsonNode? Copy(JsonNode? node) => node is null ? null : JsonNode.Parse(node.ToJsonString());

    /// <summary>An independent copy of a card, what the snapshot callers hand out.</summary>
    internal static JsonObject? Duplicate(this JsonObject? card) => (JsonObject?)Copy((JsonNode?)card);

    /// <summary>The first <paramref name="max"/> characters, what strncpy_s(_TRUNCATE) did to a C buffer.</summary>
    internal static string Cut(string? text, int max) =>
        text is null ? "" : text.Length <= max ? text : text[..max];
}
