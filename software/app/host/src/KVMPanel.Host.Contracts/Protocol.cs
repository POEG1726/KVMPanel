// Local named-pipe protocol between KVMPanel.Host (server) and KVMPanel.App (client).
// One UTF-8 JSON object per line. See docs/superpowers/specs/2026-12-08-host-csharp-rewrite-design.md.

using System.Text.Json;
using System.Text.Json.Serialization;

namespace KVMPanel.Host.Contracts;

public static class PipeProtocol
{
    /// <summary>Named pipe, current user only.</summary>
    public const string PipeName = "kvmpanel-host-v1";

    public static class Methods
    {
        public const string SettingsGet = "settings.get";
        public const string SettingsSet = "settings.set";
        public const string DisplaysList = "displays.list";
        public const string LlmModels = "llm.models";
        /// <summary>Starts or loads Basalt as the panel's buttons do: params <see cref="LlmActionParams"/>.</summary>
        public const string LlmAction = "llm.action";
        public const string BoardCall = "board.call";
        public const string BoardLogout = "board.logout";
        public const string UpdateStart = "update.start";
        public const string UpdateCancel = "update.cancel";
        public const string BclkGet = "bclk.get";
        public const string BclkConfigure = "bclk.configure";
        public const string BclkAction = "bclk.action";
        public const string AppQuit = "app.quit";
    }

    public static class Events
    {
        public const string Status = "status";
        public const string Update = "update";
    }

    public static class Errors
    {
        public const string UnknownMethod = "unknown_method";
        public const string BadParams = "bad_params";
        public const string Busy = "busy";
        public const string Unavailable = "unavailable";
        public const string Failed = "failed";
    }
}

public sealed record PipeRequest(long Id, string Method, JsonElement? Params = null);

public sealed record PipeResponse(long Id, bool Ok, JsonElement? Result = null, string? Error = null, string? Message = null);

public sealed record PipeEvent(string Event, JsonElement Data);

/// <summary>The settings window's values; stored under HKCU\Software\KVMPanel\Telemetry with the old value names.</summary>
public sealed record HostSettings(
    int IntervalMs,          // IntervalMs, 250-60000
    uint Groups,             // Groups, bits as KVMPanel.Host.Core.Telemetry.Groups (0-255)
    bool AllowClipboard,     // AllowClipboard
    string CaptureMonitor,   // CaptureMonitor, display device id, "" = primary (automatic)
    string BasaltStart,      // BasaltStart, command line, "" = no start button
    string BasaltModel);     // BasaltModel, "" = Basalt's own default

public sealed record DisplayInfo(string Id, string Name, int Left, int Top, int Right, int Bottom, int ScalePercent, bool Primary);

public sealed record LlmActionParams(string Action); // "start" | "load"

public sealed record BoardCallParams(string Method, JsonElement? Params = null);

public sealed record UpdateStartParams(string Path, string Username, string Password);

public sealed record Status(
    UsbStatus Usb,
    SamplingStatus Sampling,
    LlmStatus Llm,
    IReadOnlyList<QuotaWindow> Quota,
    BoardStatus Board,
    UpdateProgress Update,
    BclkSummary Bclk);

public sealed record UsbStatus(bool Connected, bool Peer);

public sealed record SamplingStatus(int Metrics, int Available, int Hotspots, int Junctions,
                                    bool HotspotAccessDenied, bool RyzenAccessDenied);

/// <summary>state: offline | unloaded | loading | asleep | idle | reading | generating | ...</summary>
public sealed record LlmStatus(string State, string? Model, string? NextModel, bool CanStart, double? LoadPercent);

/// <summary>One quota window as the panel card shows it. Times are Unix seconds.</summary>
public sealed record QuotaWindow(string Provider, string Label, double? UsedPercent, long? ResetAt, long? ObservedAt);

public sealed record BoardStatus(bool LoggedIn, bool NeedsPasswordChange, bool Reconnecting, int Reconnected);

/// <summary>stage: idle | digest | authorize | connect | upload | verify | install | restore | done | failed | cancelled.</summary>
public sealed record UpdateProgress(bool Running, string Stage, int Percent, string Message, string? Stc,
                                    bool Uncertain, bool RestorePending);

public sealed record BclkSummary(bool Compiled, bool Supported, string? State, double? SitimeMhz, bool Armed, bool Automatic);

/// <summary>Clock units are 0.01 MHz (10000 = 100.00 MHz), as the C collector's SIT_BCLK_* values.</summary>
public sealed record BclkPolicy(bool Allowed, bool Ramp, uint Low, uint High, uint Step, uint DelayMs);

/// <summary>Automatic mode: clocks in 0.01 MHz, loads in %, hysteresis in points, temperature in °C, power in W.</summary>
public sealed record BclkAuto(uint Base, uint Middle, uint High, uint LoadMiddle, uint LoadHigh, uint Hysteresis,
                              uint Temperature, uint Power, uint DwellSeconds);

public sealed record BclkSettings(BclkPolicy Policy, BclkAuto Automatic);

public sealed record BclkClock(bool CmosValid, bool Eclk1, bool WriteRoute, bool IdValid, bool WordValid, bool DividerValid,
                               int ChipId, int EcStatus, uint Word, double? Mhz, string Error);

public sealed record BclkView(
    bool Compiled, bool Supported, BclkSettings Settings, BclkClock Clock,
    string LastError, string LastRecovery, long CheckedMs, double? FchMhz, uint LastTarget,
    bool Busy, bool Monitoring, bool Armed, bool Automatic, bool Protection, bool LogFailed);

public sealed record BclkConfigureParams(BclkSettings Settings, bool Arm, bool Automatic);

/// <summary>action: set | raise | lower | stop | monitor_on | monitor_off | disarm. target in 0.01 MHz for set.</summary>
public sealed record BclkActionParams(string Action, uint? Target = null);

[JsonSourceGenerationOptions(PropertyNamingPolicy = JsonKnownNamingPolicy.SnakeCaseLower,
    DefaultIgnoreCondition = JsonIgnoreCondition.Never)]
[JsonSerializable(typeof(PipeRequest))]
[JsonSerializable(typeof(PipeResponse))]
[JsonSerializable(typeof(PipeEvent))]
[JsonSerializable(typeof(HostSettings))]
[JsonSerializable(typeof(DisplayInfo[]))]
[JsonSerializable(typeof(string[]))]
[JsonSerializable(typeof(LlmActionParams))]
[JsonSerializable(typeof(BoardCallParams))]
[JsonSerializable(typeof(UpdateStartParams))]
[JsonSerializable(typeof(Status))]
[JsonSerializable(typeof(UpdateProgress))]
[JsonSerializable(typeof(BclkView))]
[JsonSerializable(typeof(BclkConfigureParams))]
[JsonSerializable(typeof(BclkActionParams))]
public sealed partial class ContractsJsonContext : JsonSerializerContext;
