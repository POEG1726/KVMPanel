// The few cJSON helpers companion_ui.c relies on, over System.Text.Json.Nodes.

using System.Text.Encodings.Web;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace KVMPanel.Host.Contracts.Board;

public static class BoardJson
{
    private const double DblEpsilon = 2.220446049250313e-16;     // DBL_EPSILON, as cJSON's compare_double
    private static readonly JsonSerializerOptions Compact = new() { Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping };

    /// <summary>cJSON_PrintUnformatted: no spaces, non-ASCII text kept as is.</summary>
    public static string Print(JsonNode? node) => node is null ? "null" : node.ToJsonString(Compact);

    /// <summary>cJSON_ParseWithOpts(text, NULL, TRUE): the whole text must be one JSON value.</summary>
    public static JsonNode? Parse(string? text)
    {
        if (string.IsNullOrWhiteSpace(text)) return null;
        try { return JsonNode.Parse(text) ?? JsonValue.Create((string?)null); }
        catch (JsonException) { return null; }
    }

    public static JsonValueKind Kind(JsonNode? node) => node is null ? JsonValueKind.Undefined : node.GetValueKind();

    public static bool IsObject(JsonNode? node) => node is JsonObject;
    public static bool IsArray(JsonNode? node) => node is JsonArray;
    public static bool IsTrue(JsonNode? node) => Kind(node) == JsonValueKind.True;
    public static bool IsFalse(JsonNode? node) => Kind(node) == JsonValueKind.False;
    public static bool IsBool(JsonNode? node) => Kind(node) is JsonValueKind.True or JsonValueKind.False;
    public static bool IsNumber(JsonNode? node) => Kind(node) == JsonValueKind.Number;

    /// <summary>cJSON_GetNumberValue: NaN unless a number.</summary>
    public static double Number(JsonNode? node) =>
        IsNumber(node) ? double.Parse(node!.ToJsonString(), System.Globalization.CultureInfo.InvariantCulture) : double.NaN;   // parsed or built, any CLR number type

    /// <summary>(int)cJSON_GetNumberValue: truncates toward zero; 0 for a missing value.</summary>
    public static int Int(JsonNode? node)
    {
        var value = Number(node);
        return double.IsNaN(value) ? 0 : (int)Math.Clamp(Math.Truncate(value), int.MinValue, int.MaxValue);
    }

    /// <summary>cJSON_GetStringValue: null unless a string.</summary>
    public static string? String(JsonNode? node) => Kind(node) == JsonValueKind.String ? node!.GetValue<string>() : null;

    /// <summary>cJSON_GetObjectItemCaseSensitive on any node.</summary>
    public static JsonNode? Item(JsonNode? node, string key) => node is JsonObject o && o.TryGetPropertyValue(key, out var v) ? v : null;

    /// <summary>
    /// cJSON_Compare(a, b, TRUE): same type and value, numbers within a relative epsilon, arrays in order, objects
    /// with the same keys. A null node is a JSON null; use <see cref="MemberEqual"/> where a missing member matters.
    /// </summary>
    public static bool Equal(JsonNode? a, JsonNode? b)
    {
        var kind = Kind(a);
        var other = Kind(b);
        if (kind == JsonValueKind.Undefined) kind = JsonValueKind.Null;    // a JSON null is held as a null node
        if (other == JsonValueKind.Undefined) other = JsonValueKind.Null;
        if (kind != other) return false;
        switch (kind)
        {
            case JsonValueKind.Null:
            case JsonValueKind.True:
            case JsonValueKind.False:
                return true;
            case JsonValueKind.Number:
            {
                double x = Number(a), y = Number(b);
                return Math.Abs(x - y) <= Math.Max(Math.Abs(x), Math.Abs(y)) * DblEpsilon;
            }
            case JsonValueKind.String:
                return a!.GetValue<string>() == b!.GetValue<string>();
            case JsonValueKind.Array:
            {
                var left = (JsonArray)a!;
                var right = (JsonArray)b!;
                if (left.Count != right.Count) return false;
                for (var i = 0; i < left.Count; ++i)
                    if (!Equal(left[i], right[i])) return false;
                return true;
            }
            case JsonValueKind.Object:
            {
                var left = (JsonObject)a!;
                var right = (JsonObject)b!;
                if (left.Count != right.Count) return false;
                foreach (var (key, value) in left)
                    if (!right.TryGetPropertyValue(key, out var match) || !Equal(value, match)) return false;
                return true;
            }
            default:
                return false;
        }
    }

    /// <summary>Equality of an object member against another object's same member, missing on either side never equal.</summary>
    public static bool MemberEqual(JsonNode? value, JsonObject? before, string key) =>
        before is not null && before.TryGetPropertyValue(key, out var old) && Equal(value, old);
}
