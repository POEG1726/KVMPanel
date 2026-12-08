// Port of probe() and print_json_string() in pc-telemetry main.c: the read-only "--once" output.

using System.Globalization;
using System.Text;
using Microsoft.Win32;

namespace KVMPanel.Host.Core.Telemetry;

public static class Probe
{
    private const string SettingsPath = @"Software\KVMPanel\Telemetry";

    /// <summary>
    /// Probe the active configuration without opening the tray or sending USB reports. The output is the C
    /// printf text (UTF-8 labels, CRLF after the closing brace); write it to a UTF-8 stream without a BOM.
    /// Returns the exit code.
    /// </summary>
    public static int Run(TextWriter output) => Run(output, ConfiguredGroups());

    internal static int Run(TextWriter output, Groups groups)
    {
        using var sources = new TelemetrySources();
        var sample = new Sample();
        sources.Read(sample, groups | Groups.ProbeAllPmicRails);
        Thread.Sleep(500);
        sources.Read(sample, groups | Groups.ProbeAllPmicRails);
        try
        {
            output.Write(Format(sample));
            output.Flush();
            return 0;
        }
        catch (IOException)
        {
            return 1;
        }
    }

    /// <summary>The "Groups" setting as load_options() reads it (all groups when unset).</summary>
    internal static Groups ConfiguredGroups()
    {
        uint groups = (uint)Groups.All;
        using var key = Registry.CurrentUser.OpenSubKey(SettingsPath);
        if (key?.GetValue("Groups") is int value && key.GetValueKind("Groups") == RegistryValueKind.DWord)
            groups = unchecked((uint)value);
        return (Groups)groups & Groups.All;
    }

    internal static string Format(Sample sample)
    {
        var text = new StringBuilder();
        text.Append(CultureInfo.InvariantCulture,
                    $"{{\"hotspot_devices\":{sample.Hotspots},\"memory_junction_devices\":{sample.Junctions},");
        text.Append("\"hotspot_access_denied\":").Append(sample.HotspotAccessDenied ? "true" : "false");
        text.Append(",\"ryzen_access_denied\":").Append(sample.RyzenAccessDenied ? "true" : "false");
        text.Append(",\"metrics\":[");
        for (int i = 0; i < sample.Count; ++i)
        {
            var metric = sample.Metrics[i];
            text.Append(i != 0 ? ",{\"id\":" : "{\"id\":");
            AppendJsonString(text, metric.Id);
            text.Append(",\"device\":");
            AppendJsonString(text, metric.Label);
            if (double.IsFinite(metric.Value))
                text.Append(",\"value\":").Append(FormatG10(metric.Value)).Append('}');
            else
                text.Append(",\"value\":null}");
        }
        text.Append("]}\r\n");
        return text.ToString();
    }

    /// <summary>print_json_string: escape quote and backslash, control characters as \u00XX, the rest verbatim.</summary>
    internal static void AppendJsonString(StringBuilder text, string value)
    {
        text.Append('"');
        foreach (var ch in value)
        {
            if (ch == '"' || ch == '\\')
                text.Append('\\');
            if (ch < 32)
                text.Append(CultureInfo.InvariantCulture, $"\\u{(int)ch:x4}");
            else
                text.Append(ch);
        }
        text.Append('"');
    }

    /// <summary>printf("%.10g") for a finite value.</summary>
    internal static string FormatG10(double value)
    {
        const int precision = 10;
        if (value == 0)
            return double.IsNegative(value) ? "-0" : "0";
        // Round to the precision first; the exponent of the rounded value picks the style, as C requires.
        var scientific = value.ToString("E" + (precision - 1), CultureInfo.InvariantCulture);
        int mark = scientific.IndexOf('E');
        int exponent = int.Parse(scientific.AsSpan(mark + 1), NumberStyles.AllowLeadingSign, CultureInfo.InvariantCulture);
        if (exponent < -4 || exponent >= precision)
        {
            var mantissa = TrimZeros(scientific[..mark]);
            return $"{mantissa}e{(exponent < 0 ? '-' : '+')}{Math.Abs(exponent):00}";
        }
        return TrimZeros(value.ToString("F" + (precision - 1 - exponent), CultureInfo.InvariantCulture));
    }

    private static string TrimZeros(string number)
    {
        if (!number.Contains('.'))
            return number;
        number = number.TrimEnd('0');
        return number.EndsWith('.') ? number[..^1] : number;
    }
}
