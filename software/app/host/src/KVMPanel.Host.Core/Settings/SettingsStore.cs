// Port of the settings part of pc-telemetry main.c (load_options, save_options, apply_controls).

using KVMPanel.Host.Contracts;
using KVMPanel.Host.Core.Telemetry;
using Microsoft.Win32;

namespace KVMPanel.Host.Core.Settings;

/// <summary>The current user's settings under HKCU\Software\KVMPanel\Telemetry, with the C collector's value names.</summary>
public sealed class SettingsStore
{
    public const string KeyPath = @"Software\KVMPanel\Telemetry";
    /// <summary>LOCAL_LLM_NAME - 1 and COMMAND_LIMIT - 1 in the C collector.</summary>
    public const int ModelLimit = 128, CommandLimit = 2047;

    private readonly Lock gate = new();
    private readonly string keyPath;
    private HostSettings current;

    public SettingsStore(string keyPath = KeyPath)
    {
        this.keyPath = keyPath;
        current = Load();
    }

    /// <summary>Bumped on every successful save; the USB thread starts a new session when it changes.</summary>
    public uint Generation { get; private set; } = 1;

    public HostSettings Current
    {
        get { lock (gate) return current; }
    }

    public event Action<HostSettings>? Changed;

    public static HostSettings Defaults { get; } =
        new(TelemetryLimits.DefaultInterval, (uint)Groups.All, false, "", "");

    /// <summary>Read the stored values; a missing or out-of-range value falls back to its default.
    /// A CaptureMonitor value left by older versions is ignored and kept as it is.</summary>
    public HostSettings Load()
    {
        using var key = Registry.CurrentUser.OpenSubKey(keyPath);
        var d = Defaults;
        if (key is null)
            return d;
        int interval = key.GetValue("IntervalMs") is int i && i >= TelemetryLimits.MinInterval &&
                       i <= TelemetryLimits.MaxInterval ? i : d.IntervalMs;
        uint groups = key.GetValue("Groups") is int g ? (uint)g & (uint)Groups.All : d.Groups;
        bool clipboard = key.GetValue("AllowClipboard") is int c ? c == 1 : d.AllowClipboard;
        return new HostSettings(interval, groups, clipboard, String(key, "BasaltStart"), String(key, "BasaltModel"));

        static string String(RegistryKey key, string name) =>
            key.GetValue(name, null, RegistryValueOptions.DoNotExpandEnvironmentNames) is string s &&
            key.GetValueKind(name) == RegistryValueKind.String ? s : "";
    }

    /// <summary>The Chinese message the settings window shows, or null when the values can be saved.</summary>
    public static string? Validate(HostSettings settings)
    {
        if (settings.IntervalMs < TelemetryLimits.MinInterval || settings.IntervalMs > TelemetryLimits.MaxInterval)
            return "Enter a sampling interval of 250–60000 ms.";
        if (settings.BasaltStart.Length > CommandLimit)
            return "The Basalt start command is too long.";
        if (settings.BasaltModel.Length > ModelLimit)
            return "The default model name is too long.";
        return null;
    }

    /// <summary>Validate, write every value, then publish the new settings. Throws <see cref="SettingsException"/>.</summary>
    public HostSettings Save(HostSettings settings)
    {
        if (Validate(settings) is { } problem)
            throw new SettingsException(problem);
        settings = settings with { Groups = settings.Groups & (uint)Groups.All };
        try
        {
            using var key = Registry.CurrentUser.CreateSubKey(keyPath, writable: true);
            key.SetValue("IntervalMs", settings.IntervalMs, RegistryValueKind.DWord);
            key.SetValue("Groups", unchecked((int)settings.Groups), RegistryValueKind.DWord);
            key.SetValue("AllowClipboard", settings.AllowClipboard ? 1 : 0, RegistryValueKind.DWord);
            key.SetValue("BasaltStart", settings.BasaltStart, RegistryValueKind.String);
            key.SetValue("BasaltModel", settings.BasaltModel, RegistryValueKind.String);
        }
        catch (Exception ex) when (ex is UnauthorizedAccessException or IOException or System.Security.SecurityException)
        {
            throw new SettingsException("Could not save the current user's settings.");
        }
        lock (gate)
        {
            current = settings;
            ++Generation;
        }
        Changed?.Invoke(settings);
        return settings;
    }
}

public sealed class SettingsException(string message) : Exception(message);
