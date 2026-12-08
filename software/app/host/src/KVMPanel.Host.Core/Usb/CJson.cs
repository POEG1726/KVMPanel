// cJSON 1.7 compatible output and lookups, so the wire JSON matches the C host byte for byte.

using System.Globalization;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace KVMPanel.Host.Core.Usb;

/// <summary>A growable UTF-8 buffer that is cleared when it grows or is disposed (it may hold credentials).</summary>
internal sealed class CJsonWriter : IDisposable
{
    private byte[] buffer = new byte[256];

    public int Length { get; private set; }
    public ReadOnlySpan<byte> Written => buffer.AsSpan(0, Length);

    private Span<byte> Reserve(int count)
    {
        if (Length + count > buffer.Length)
        {
            var larger = new byte[Math.Max(buffer.Length * 2, Length + count)];
            buffer.AsSpan(0, Length).CopyTo(larger);
            Array.Clear(buffer);
            buffer = larger;
        }
        var span = buffer.AsSpan(Length, count);
        Length += count;
        return span;
    }

    public void Raw(ReadOnlySpan<byte> bytes) => bytes.CopyTo(Reserve(bytes.Length));
    public void Raw(byte value) => Reserve(1)[0] = value;
    public void Raw(string ascii)
    {
        var span = Reserve(ascii.Length);
        for (int i = 0; i < ascii.Length; ++i)
            span[i] = (byte)ascii[i];
    }

    /// <summary>print_string_ptr: escape quote, backslash, \b \f \n \r \t and other bytes below 32; keep UTF-8 as is.</summary>
    public void String(ReadOnlySpan<byte> utf8)
    {
        Raw((byte)'"');
        foreach (var c in utf8)
        {
            switch (c)
            {
                case (byte)'"': Raw("\\\""); break;
                case (byte)'\\': Raw("\\\\"); break;
                case (byte)'\b': Raw("\\b"); break;
                case (byte)'\f': Raw("\\f"); break;
                case (byte)'\n': Raw("\\n"); break;
                case (byte)'\r': Raw("\\r"); break;
                case (byte)'\t': Raw("\\t"); break;
                default:
                    if (c < 32)
                        Raw($"\\u{c:x4}");
                    else
                        Raw(c);
                    break;
            }
        }
        Raw((byte)'"');
    }

    public void String(string value)
    {
        var bytes = Encoding.UTF8.GetBytes(value);
        String(bytes);
        Array.Clear(bytes);
    }

    public byte[] ToArray() => Written.ToArray();

    public void Dispose()
    {
        Array.Clear(buffer);
        Length = 0;
    }
}

internal static class CJson
{
    /// <summary>cJSON_PrintUnformatted.</summary>
    public static byte[] Print(JsonNode? node)
    {
        using var writer = new CJsonWriter();
        Write(writer, node);
        return writer.ToArray();
    }

    public static string PrintString(JsonNode? node) => Encoding.UTF8.GetString(Print(node));

    public static void Write(CJsonWriter writer, JsonNode? node)
    {
        switch (node)
        {
            case null:
                writer.Raw("null");
                break;
            case JsonObject obj:
            {
                writer.Raw((byte)'{');
                bool first = true;
                foreach (var (key, value) in obj)
                {
                    if (!first)
                        writer.Raw((byte)',');
                    first = false;
                    writer.String(key);
                    writer.Raw((byte)':');
                    Write(writer, value);
                }
                writer.Raw((byte)'}');
                break;
            }
            case JsonArray array:
            {
                writer.Raw((byte)'[');
                for (int i = 0; i < array.Count; ++i)
                {
                    if (i > 0)
                        writer.Raw((byte)',');
                    Write(writer, array[i]);
                }
                writer.Raw((byte)']');
                break;
            }
            default:
                switch (node.GetValueKind())
                {
                    case JsonValueKind.True: writer.Raw("true"); break;
                    case JsonValueKind.False: writer.Raw("false"); break;
                    case JsonValueKind.Number: writer.Raw(Number(ToDouble(node))); break;
                    case JsonValueKind.String: writer.String(ToText(node)); break;
                    default: writer.Raw("null"); break;
                }
                break;
        }
    }

    /// <summary>cJSON keeps every number as a double; non-finite values print as null.</summary>
    private static double ToDouble(JsonNode node)
    {
        if (node is JsonValue value)
        {
            if (value.TryGetValue<double>(out var d))
                return d;
            if (value.TryGetValue<float>(out var f))
                return f;
            if (value.TryGetValue<decimal>(out var m))
                return (double)m;
        }
        return double.Parse(node.ToJsonString(), NumberStyles.Float, CultureInfo.InvariantCulture);
    }

    private static string ToText(JsonNode node)
    {
        if (node is JsonValue value && value.TryGetValue<string>(out var text))
            return text;
        using var document = JsonDocument.Parse(node.ToJsonString());
        return document.RootElement.GetString() ?? "";
    }

    /// <summary>print_number: "%d" for doubles equal to their saturated int, else "%1.15g" or "%1.17g".</summary>
    public static string Number(double d)
    {
        if (double.IsNaN(d) || double.IsInfinity(d))
            return "null";
        int valueint = d >= int.MaxValue ? int.MaxValue : d <= int.MinValue ? int.MinValue : (int)d;
        if (d == valueint)
            return valueint.ToString(CultureInfo.InvariantCulture);
        var text = FormatG(d, 15);
        if (!double.TryParse(text, NumberStyles.Float, CultureInfo.InvariantCulture, out var test) ||
            !CompareDouble(test, d))
            text = FormatG(d, 17);
        return text;
    }

    private const double DblEpsilon = 2.220446049250313e-16;

    /// <summary>compare_double: equal within DBL_EPSILON relative to the larger magnitude.</summary>
    public static bool CompareDouble(double a, double b)
    {
        double max = Math.Max(Math.Abs(a), Math.Abs(b));
        return Math.Abs(a - b) <= max * DblEpsilon;
    }

    /// <summary>The C library's "%.{precision}g" for finite values.</summary>
    public static string FormatG(double value, int precision)
    {
        if (double.IsNaN(value))
            return "nan";
        if (double.IsInfinity(value))
            return value < 0 ? "-inf" : "inf";
        if (precision < 1)
            precision = 1;
        var e = value.ToString("E" + (precision - 1).ToString(CultureInfo.InvariantCulture), CultureInfo.InvariantCulture);
        bool negative = e[0] == '-';
        if (negative)
            e = e[1..];
        int mark = e.IndexOf('E');
        var digits = (e[..mark]).Replace(".", "", StringComparison.Ordinal);
        int exponent = int.Parse(e[(mark + 1)..], NumberStyles.AllowLeadingSign, CultureInfo.InvariantCulture);
        string result;
        if (exponent < -4 || exponent >= precision)
        {
            var fraction = digits[1..].TrimEnd('0');
            result = digits[..1] + (fraction.Length > 0 ? "." + fraction : "") + "e" +
                     (exponent < 0 ? "-" : "+") + Math.Abs(exponent).ToString("00", CultureInfo.InvariantCulture);
        }
        else
        {
            string whole, fraction;
            if (exponent >= 0)
            {
                whole = digits[..(exponent + 1)];
                fraction = digits[(exponent + 1)..];
            }
            else
            {
                whole = "0";
                fraction = new string('0', -exponent - 1) + digits;
            }
            fraction = fraction.TrimEnd('0');
            result = whole + (fraction.Length > 0 ? "." + fraction : "");
        }
        return negative ? "-" + result : result;
    }

    /// <summary>cJSON_ParseWithOpts(..., require_null_terminated): the text ends at the first NUL; null on failure.</summary>
    public static JsonNode? Parse(ReadOnlySpan<byte> utf8)
    {
        int end = utf8.IndexOf((byte)0);
        if (end >= 0)
            utf8 = utf8[..end];
        try
        {
            return JsonNode.Parse(utf8);
        }
        catch (JsonException)
        {
            return null;
        }
        catch (ArgumentException)
        {
            return null;
        }
    }

    /// <summary>cJSON_GetObjectItemCaseSensitive; <paramref name="present"/> tells a JSON null from a missing item.</summary>
    public static JsonNode? Item(JsonNode? obj, string key, out bool present)
    {
        if (obj is JsonObject o && o.TryGetPropertyValue(key, out var value))
        {
            present = true;
            return value;
        }
        present = false;
        return null;
    }

    public static JsonNode? Item(JsonNode? obj, string key) => Item(obj, key, out _);

    /// <summary>cJSON_GetStringValue of an item, null when it is missing or not a string.</summary>
    public static string? StringItem(JsonNode? obj, string key)
    {
        var item = Item(obj, key);
        return item is JsonValue value && value.GetValueKind() == JsonValueKind.String ? ToText(item) : null;
    }

    /// <summary>cJSON_IsTrue of an item.</summary>
    public static bool IsTrue(JsonNode? obj, string key) =>
        Item(obj, key) is JsonValue value && value.GetValueKind() == JsonValueKind.True;

    /// <summary>cJSON_GetNumberValue of an item, NaN when it is missing or not a number.</summary>
    public static double NumberItem(JsonNode? obj, string key)
    {
        var item = Item(obj, key);
        return item is JsonValue value && value.GetValueKind() == JsonValueKind.Number ? ToDouble(item) : double.NaN;
    }

    /// <summary>cJSON_Compare(a, b, true) for two present items (a JSON null equals a JSON null).</summary>
    public static bool Equal(JsonNode? a, JsonNode? b)
    {
        var kind = a?.GetValueKind() ?? JsonValueKind.Null;
        if (kind != (b?.GetValueKind() ?? JsonValueKind.Null))
            return false;
        switch (kind)
        {
            case JsonValueKind.Null:
            case JsonValueKind.True:
            case JsonValueKind.False:
                return true;
            case JsonValueKind.Number:
                return CompareDouble(ToDouble(a!), ToDouble(b!));
            case JsonValueKind.String:
                return string.Equals(ToText(a!), ToText(b!), StringComparison.Ordinal);
            case JsonValueKind.Array:
            {
                var x = (JsonArray)a!;
                var y = (JsonArray)b!;
                if (x.Count != y.Count)
                    return false;
                for (int i = 0; i < x.Count; ++i)
                    if (!Equal(x[i], y[i]))
                        return false;
                return true;
            }
            case JsonValueKind.Object:
            {
                var x = (JsonObject)a!;
                var y = (JsonObject)b!;
                foreach (var (key, value) in x)
                    if (!y.TryGetPropertyValue(key, out var other) || !Equal(value, other))
                        return false;
                foreach (var (key, _) in y)
                    if (!x.ContainsKey(key))
                        return false;
                return true;
            }
            default:
                return false;
        }
    }
}
