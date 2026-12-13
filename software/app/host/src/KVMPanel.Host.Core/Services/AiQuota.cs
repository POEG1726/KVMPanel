// Port of pc-telemetry ai_quota.c and ai_quota.h: Codex and Claude Code usage windows for the Dashboard.

using System.Diagnostics;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using static KVMPanel.Host.Core.Services.JsonCard;

namespace KVMPanel.Host.Core.Services;

/// <summary>
/// Reads Codex through its read-only quota RPC and Claude Code from the status-line cache under
/// %LOCALAPPDATA%\KVMPanel, and keeps the provider windows the Dashboard's quota card shows.
/// </summary>
public sealed class AiQuota : IDisposable
{
    internal const int JsonLimit = 65536, PathLimit = 1024;
    internal const int CodexDeadlineMs = 4000, CodexRefreshMs = 180000, CodexRetryMs = 30000, StaleSeconds = 900;
    internal const string CacheDirectory = "KVMPanel", CacheFile = "claude-quota.json",
                         CodexOverrideEnv = "KVMPANEL_CODEX_EXE";
    internal static readonly string[] ClaudeKeys = ["five_hour", "seven_day"];
    internal static readonly string[] ClaudeLabels = ["5 h", "7 d"];

    /// <summary>
    /// One usage window: the percent used, when it resets and when it was last seen (Unix seconds), and the
    /// provider's subscription name when known.
    /// </summary>
    internal sealed record Window(string Label, double Used, long ResetAt, long ObservedAt, bool HasUsed,
                                  string? Plan = null);

    private readonly object _gate = new();
    private Thread? _worker;
    private readonly ManualResetEvent _stop = new(false);
    private readonly AutoResetEvent _refresh = new(false);
    private string _localAppData = "", _claudeConfig = "";
    private Window[] _codex =
    [
        new Window("Primary", double.NaN, 0, 0, false),
        new Window("", double.NaN, 0, 0, false),
    ];

    private Window[] _claude =
    [
        new Window("5 h", double.NaN, 0, 0, false),
        new Window("7 d", double.NaN, 0, 0, false),
    ];

    /// <summary>Start the provider worker before starting publication. Returns false when it could not start.</summary>
    public bool Start()
    {
        lock (_gate)
        {
            if (_worker is not null)
                return true;
            _localAppData = Environment.GetEnvironmentVariable("LOCALAPPDATA") ?? "";
            _claudeConfig = ClaudeConfigDirectory(Environment.GetEnvironmentVariable("CLAUDE_CONFIG_DIR"),
                                                  Environment.GetEnvironmentVariable("USERPROFILE"));
            _stop.Reset();
            _refresh.Reset();
            try
            {
                var worker = new Thread(Poll) { IsBackground = true, Name = "KVMPanel.AiQuota" };
                _worker = worker;
                worker.Start();
                return true;
            }
            catch (Exception e) when (e is InvalidOperationException or OutOfMemoryException)
            {
                _worker = null;
                return false;
            }
        }
    }

    /// <summary>Stop the provider worker after publication has stopped.</summary>
    public void Stop()
    {
        Thread? worker;
        lock (_gate)
        {
            worker = _worker;
            _worker = null;
        }
        if (worker is null)
            return;
        _stop.Set();
        worker.Join();
    }

    public void Dispose() => Stop();

    /// <summary>
    /// An owned quota array (the "quotas" document the card carries) and a request for a background refresh.
    /// Null windows are absent readings, not zeros; stale or already reset windows read as absent.
    /// </summary>
    public JsonArray Snapshot()
    {
        _refresh.Set();
        Window[] codex, claude;
        lock (_gate)
        {
            codex = _codex;
            claude = _claude;
        }
        return BuildSnapshot(codex, claude, UxTime());
    }

    /// <summary>
    /// The --statusline mode: read Claude Code's status-line JSON on <paramref name="input"/> and cache the quota
    /// windows. Like the C version it prints nothing on <paramref name="output"/>: the panel card shows the
    /// numbers, and any earlier status line keeps its own text. Returns the process exit code.
    /// </summary>
    public static int StatusLine(TextReader input, TextWriter output) =>
        StatusLine(input, output, Environment.GetEnvironmentVariable("LOCALAPPDATA") ?? "");

    /// <summary>The quota windows of a card: both Codex windows first, then both Claude windows.</summary>
    internal static JsonArray BuildSnapshot(Window[] codex, Window[] claude, long now)
    {
        var array = new JsonArray();
        AppendWindows(array, "codex", codex, now);
        AppendWindows(array, "claude", claude, now);
        return array;
    }

    private static void AppendWindows(JsonArray array, string provider, Window[] windows, long now)
    {
        foreach (var entry in windows)
        {
            if (entry.Label.Length == 0)
                continue;
            var window = entry;
            if (window.ObservedAt == 0 || now - window.ObservedAt > StaleSeconds || window.ObservedAt > now + 60 ||
                (window.ResetAt > 0 && window.ResetAt <= now))
            {
                window = window with { HasUsed = false, ResetAt = 0 };
            }
            var item = new JsonObject { ["provider"] = provider };
            if (window.Plan is { Length: > 0 } plan)
                item["plan"] = plan;
            item["label"] = window.Label;
            AddReadings(item, window);
            array.Add((JsonNode)item);
        }
    }

    private static void AddReadings(JsonObject item, Window window)
    {
        item["used_percent"] = window.HasUsed ? JsonValue.Create(window.Used) : null;
        item["reset_at"] = window.ResetAt > 0 ? JsonValue.Create((double)window.ResetAt) : null;
        item["observed_at"] = window.ObservedAt > 0 ? JsonValue.Create((double)window.ObservedAt) : null;
    }

    /// <summary>One window of a provider document; observed only when it carries a reading or a reset time.</summary>
    internal static Window GetWindow(JsonNode? value, string usedKey, string resetKey, long now, string label = "")
    {
        double? percent = Finite(Member(value, usedKey));
        long resetAt = Timestamp(Member(value, resetKey));
        bool hasUsed = percent is { } used && used >= 0 && used <= 100;
        return new Window(label, percent ?? double.NaN, resetAt, hasUsed || resetAt != 0 ? now : 0, hasUsed);
    }

    /// <summary>A whole, positive unix time in a JSON number; 0 for anything else.</summary>
    internal static long Timestamp(JsonNode? value)
    {
        double? number = Finite(value);
        return number is { } n && n > 0 && n <= 9999999999.0 && n == Math.Floor(n) ? (long)n : 0;
    }

    /// <summary>"N d", "N h" or "N min" from a Codex window's duration in minutes, else the fallback label.</summary>
    internal static string CodexWindowLabel(JsonNode? value, string fallback)
    {
        double? minutes = Number(value, "windowDurationMins");
        if (minutes is not { } mins || mins <= 0 || mins > 525600 || mins != Math.Floor(mins))
            return fallback;
        uint duration = (uint)mins;
        if (duration % 1440 == 0)
            return $"{duration / 1440} d";
        if (duration % 60 == 0)
            return $"{duration / 60} h";
        return $"{duration} min";
    }

    /// <summary>Both Codex windows of an account/rateLimits/read reply; false when it carries neither.</summary>
    internal static bool ReadCodexWindows(JsonNode? response, Window[] windows)
    {
        var result = Member(response, "result");
        var limits = Member(Member(result, "rateLimitsByLimitId"), "codex") as JsonObject;
        limits ??= Member(result, "rateLimits") as JsonObject;
        if (limits is null)
            return false;
        var primary = Member(limits, "primary");
        var secondary = Member(limits, "secondary");
        long now = UxTime();
        var plan = CodexPlan(Member(limits, "planType") as JsonValue);
        windows[0] = GetWindow(primary, "usedPercent", "resetsAt", now, CodexWindowLabel(primary, "Primary"))
            with { Plan = plan };
        windows[1] = GetWindow(secondary, "usedPercent", "resetsAt", now,
                               secondary is JsonObject ? CodexWindowLabel(secondary, "Secondary") : "")
            with { Plan = plan };
        return windows[0].ObservedAt > 0 || windows[1].ObservedAt > 0;
    }

    /// <summary>The display name of a Codex planType (plus, pro, team, ...); null when absent or unknown.</summary>
    internal static string? CodexPlan(JsonValue? value)
    {
        if (value is null || !value.TryGetValue<string>(out var type))
            return null;
        return type switch
        {
            "" or "unknown" => null,
            "prolite" => "Pro Lite",
            "promax" => "Pro Max",
            "edu_plus" => "Edu Plus",
            "edu_pro" => "Edu Pro",
            "sci_plus" => "Sci Plus",
            _ when type.Contains("business") => "Business",
            _ when type.StartsWith("ent") => "Enterprise",
            _ => Title(type),
        };
    }

    /// <summary>
    /// The Claude subscription from Claude Code's credentials file, e.g. "Max 20x" or "Pro". Reads only the
    /// subscriptionType and rateLimitTier fields; the tokens in the same file are never kept.
    /// </summary>
    internal static string? ReadClaudePlan(string configDirectory)
    {
        if (configDirectory.Length == 0)
            return null;
        try
        {
            var path = Path.Combine(configDirectory, ".credentials.json");
            using var file = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            if (file.Length > JsonLimit)
                return null;
            using var document = JsonDocument.Parse(file);
            if (!document.RootElement.TryGetProperty("claudeAiOauth", out var oauth) ||
                oauth.ValueKind != JsonValueKind.Object)
                return null;
            static string? Text(JsonElement parent, string name) =>
                parent.TryGetProperty(name, out var v) && v.ValueKind == JsonValueKind.String ? v.GetString() : null;
            return ClaudePlan(Text(oauth, "subscriptionType"), Text(oauth, "rateLimitTier"));
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or ArgumentException or
                                       JsonException or NotSupportedException)
        {
            return null;
        }
    }

    /// <summary>"max" with tier default_claude_max_20x is "Max 20x"; "pro" is "Pro".</summary>
    internal static string? ClaudePlan(string? subscription, string? tier)
    {
        if (string.IsNullOrWhiteSpace(subscription) || subscription.Length > 32)
            return null;
        var plan = Title(subscription);
        if (subscription == "max" && tier is not null)
        {
            if (tier.EndsWith("_20x"))
                plan += " 20x";
            else if (tier.EndsWith("_5x"))
                plan += " 5x";
        }
        return plan;
    }

    /// <summary>CLAUDE_CONFIG_DIR when set, else %USERPROFILE%\.claude; empty when neither is usable.</summary>
    internal static string ClaudeConfigDirectory(string? configDir, string? userProfile)
    {
        if (!string.IsNullOrEmpty(configDir) && AbsoluteDrivePath(configDir))
            return configDir;
        return !string.IsNullOrEmpty(userProfile) && AbsoluteDrivePath(userProfile)
            ? Path.Combine(userProfile, ".claude") : "";
    }

    private static string Title(string word) =>
        string.Join(' ', word.Split('_', StringSplitOptions.RemoveEmptyEntries)
                             .Select(part => char.ToUpperInvariant(part[0]) + part[1..]));

    /// <summary>The Claude windows from the status-line cache; null when it is missing, odd or unreadable.</summary>
    internal static Window[]? ReadClaude(string localAppData)
    {
        if (!CachePaths(localAppData, out _, out var path))
            return null;
        JsonNode? document;
        try
        {
            using var file = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read | FileShare.Delete);
            document = ReadDocument(file);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or ArgumentException)
        {
            return null;
        }
        if (document is not JsonObject root)
            return null;
        var windows = new Window[ClaudeKeys.Length];
        for (int i = 0; i < ClaudeKeys.Length; ++i)
        {
            var item = Member(root, ClaudeKeys[i]);
            long observed = Timestamp(Member(item, "observed_at"));
            windows[i] = GetWindow(item, "used_percent", "reset_at", observed, ClaudeLabels[i]);
        }
        return windows;
    }

    /// <summary>Atomically replace only the quota cache so readers never see partial samples.</summary>
    internal static bool WriteClaude(Window[] windows, string localAppData)
    {
        if (!CachePaths(localAppData, out var directory, out var path))
            return false;
        string? temporary = null;
        try
        {
            Directory.CreateDirectory(directory);
            temporary = Path.Combine(directory, "KQP" + Guid.NewGuid().ToString("N")[..8] + ".tmp");
            var document = new JsonObject();
            for (int i = 0; i < ClaudeKeys.Length && i < windows.Length; ++i)
            {
                var item = new JsonObject();
                AddReadings(item, windows[i]);
                document[ClaudeKeys[i]] = (JsonNode)item;
            }
            File.WriteAllBytes(temporary, Encoding.UTF8.GetBytes(document.ToJsonString()));
            File.Move(temporary, path, overwrite: true);
            return true;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            if (temporary is not null)
            {
                try
                {
                    File.Delete(temporary);
                }
                catch (Exception)
                {
                }
            }
            return false;
        }
    }

    /// <summary>%LOCALAPPDATA%\KVMPanel and the Claude quota cache inside it.</summary>
    internal static bool CachePaths(string localAppData, out string directory, out string path)
    {
        bool usable = localAppData.Length > 0 && localAppData.Length < PathLimit;
        directory = usable ? Path.Combine(localAppData, CacheDirectory) : "";
        path = usable ? Path.Combine(directory, CacheFile) : "";
        return usable;
    }

    /// <summary>
    /// Read a bounded JSON document from a stream and require complete JSON; null when it is empty, fills the
    /// buffer or holds a NUL, as C's read_document did.
    /// </summary>
    internal static JsonNode? ReadDocument(Stream stream)
    {
        var buffer = new byte[JsonLimit + 1];
        int total = 0;
        while (total < JsonLimit)
        {
            int got;
            try
            {
                got = stream.Read(buffer, total, JsonLimit - total);
            }
            catch (IOException)
            {
                break; /* a closed pipe or end of file is the end of the document */
            }
            if (got == 0)
                break;
            total += got;
        }
        if (total is 0 or JsonLimit)
            return null;
        for (int i = 0; i < total; ++i)
        {
            if (buffer[i] == 0)
                return null;
        }
        try
        {
            return JsonNode.Parse(buffer.AsSpan(0, total));
        }
        catch (JsonException)
        {
            return null;
        }
    }

    /// <summary>The same bounded document from text input, for the status-line mode.</summary>
    internal static JsonNode? ReadDocument(TextReader input)
    {
        var chars = new char[JsonLimit + 1];
        int total = 0;
        while (total < JsonLimit)
        {
            int got;
            try
            {
                got = input.ReadBlock(chars, total, JsonLimit - total);
            }
            catch (IOException)
            {
                break;
            }
            if (got == 0)
                break;
            total += got;
        }
        if (total is 0 or JsonLimit)
            return null;
        for (int i = 0; i < total; ++i)
        {
            if (chars[i] == '\0')
                return null;
        }
        try
        {
            return JsonNode.Parse(new string(chars, 0, total));
        }
        catch (JsonException)
        {
            return null;
        }
    }

    /// <summary>Both Claude windows with no reading yet, for a status-line run without a cache.</summary>
    private static Window[] UnreadWindows()
    {
        var windows = new Window[ClaudeLabels.Length];
        for (int i = 0; i < ClaudeLabels.Length; ++i)
            windows[i] = new Window(ClaudeLabels[i], double.NaN, 0, 0, false);
        return windows;
    }

    internal static int StatusLine(TextReader input, TextWriter output, string localAppData)
    {
        if (ReadDocument(input) is not JsonObject document)
            return 1;
        var limits = Member(document, "rate_limits");
        long now = UxTime();
        var windows = ReadClaude(localAppData) ?? UnreadWindows();
        bool updated = false;
        for (int i = 0; i < ClaudeKeys.Length; ++i)
        {
            var sample = GetWindow(Member(limits, ClaudeKeys[i]), "used_percentage", "resets_at", now);
            if (sample.ObservedAt > 0 && (sample.ResetAt == 0 || sample.ResetAt > now))
            {
                windows[i] = sample with { Label = ClaudeLabels[i] };
                updated = true;
            }
        }
        return !updated || WriteClaude(windows, localAppData) ? 0 : 1;
    }

    /// <summary>An absolute drive path, what C's absolute_drive_path accepted.</summary>
    internal static bool AbsoluteDrivePath(string path) =>
        path.Length > 2 && path[1] == ':' && (path[2] == '\\' || path[2] == '/');

    private static bool ExecutableExists(string path) => AbsoluteDrivePath(path) && File.Exists(path);

    /// <summary>Locate the native executable from the override, trusted absolute PATH entries or the desktop install.</summary>
    internal static string? CodexExecutable(string localAppData, string? @override, string? path)
    {
        if (!string.IsNullOrEmpty(@override))
            return ExecutableExists(@override!) ? @override : null;
        if (!string.IsNullOrEmpty(path))
        {
            foreach (var part in path!.Split(';', StringSplitOptions.RemoveEmptyEntries))
            {
                var directory = part;
                if (directory.Length > 2 && directory[0] == '"' && directory[^1] == '"')
                    directory = directory[1..^1];
                if (!AbsoluteDrivePath(directory) || directory.Length >= PathLimit - 12)
                    continue;
                var candidate = Path.Combine(directory, "codex.exe");
                if (ExecutableExists(candidate))
                    return candidate;
            }
        }
        if (localAppData.Length == 0)
            return null;
        var desktop = Path.Combine(localAppData, @"Programs\OpenAI\Codex\bin\codex.exe");
        return ExecutableExists(desktop) ? desktop : null;
    }

    private void Poll()
    {
        long nextCodex = 0;
        while (WaitHandle.WaitAny([_stop, _refresh], Timeout.Infinite) != 0)
        {
            var claude = ReadClaude(_localAppData);
            var claudePlan = ReadClaudePlan(_claudeConfig);
            lock (_gate)
                _claude = Array.ConvertAll(claude ?? _claude, window => window with { Plan = claudePlan });
            if (Environment.TickCount64 >= nextCodex)
            {
                var codex = QueryCodex(_localAppData);
                nextCodex = Environment.TickCount64 + (codex is not null ? CodexRefreshMs : CodexRetryMs);
                if (codex is not null)
                {
                    lock (_gate)
                    {
                        if (codex[1].Label.Length == 0)
                            codex[1] = codex[1] with { Label = _codex[1].Label };
                        _codex = codex;
                    }
                }
            }
        }
    }

    private static long UxTime() => DateTimeOffset.UtcNow.ToUnixTimeSeconds();

    /// <summary>Query the documented read-only quota RPC over a bounded private stdio connection.</summary>
    private static Window[]? QueryCodex(string localAppData)
    {
        var executable = CodexExecutable(localAppData, Environment.GetEnvironmentVariable(CodexOverrideEnv),
                                         Environment.GetEnvironmentVariable("PATH"));
        if (executable is null)
            return null;
        Process? process = null;
        try
        {
            process = Process.Start(new ProcessStartInfo(executable, "app-server --listen stdio://")
            {
                WorkingDirectory = localAppData,
                UseShellExecute = false,
                CreateNoWindow = true,
                RedirectStandardInput = true,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
            });
            if (process is null)
                return null;
            process.ErrorDataReceived += (_, _) => { }; /* C sent the child's error stream to NUL */
            process.BeginErrorReadLine();
            var stdin = process.StandardInput.BaseStream;
            var stdout = process.StandardOutput.BaseStream;
            var deadline = Environment.TickCount64 + CodexDeadlineMs;
            if (!SendRpc(stdin, """{"id":1,"method":"initialize","params":{"clientInfo":{"name":"kvmpanel","title":"KVMPanel","version":"1.0"}}}"""))
                return null;
            if (Member(WaitRpc(stdout, 1, deadline), "result") is not JsonObject)
                return null;
            if (!SendRpc(stdin, """{"method":"initialized","params":{}}""") ||
                !SendRpc(stdin, """{"id":2,"method":"account/rateLimits/read"}"""))
                return null;
            var windows = new Window[2];
            if (!ReadCodexWindows(WaitRpc(stdout, 2, deadline), windows))
                return null;
            return windows;
        }
        catch (Exception e) when (e is InvalidOperationException or IOException or NotSupportedException or
                                    OperationCanceledException or UnauthorizedAccessException)
        {
            return null;
        }
        finally
        {
            if (process is not null)
                StopChild(process);
        }
    }

    /// <summary>Send one JSON-RPC line to the child.</summary>
    private static bool SendRpc(Stream stream, string json)
    {
        var payload = Encoding.UTF8.GetBytes(json + "\n");
        try
        {
            stream.Write(payload);
            stream.Flush();
            return true;
        }
        catch (Exception e) when (e is IOException or NotSupportedException)
        {
            return false;
        }
    }

    /// <summary>Consume newline-delimited JSON-RPC until the matching response, the deadline or the end of input.</summary>
    internal static JsonNode? WaitRpc(Stream reader, int id, long deadlineMs)
    {
        var buffer = new List<byte>(4096);
        var chunk = new byte[4096];
        while (Environment.TickCount64 < deadlineMs)
        {
            int newline = buffer.IndexOf((byte)'\n');
            if (newline >= 0)
            {
                byte[] line = [.. buffer.GetRange(0, newline)];
                buffer.RemoveRange(0, newline + 1);
                var message = ParseRpcLine(line);
                if (Finite(Member(message, "id")) is { } messageId && messageId == id)
                    return message;
                continue;
            }
            if (buffer.Count > JsonLimit)
                return null;
            int got;
            try
            {
                using var timeout = new CancellationTokenSource(
                    TimeSpan.FromMilliseconds(Math.Max(1, deadlineMs - Environment.TickCount64)));
                got = reader.ReadAsync(chunk, timeout.Token).AsTask().GetAwaiter().GetResult();
            }
            catch (Exception e) when (e is OperationCanceledException or IOException or NotSupportedException)
            {
                return null; /* C gave up once its deadline passed; the child is dropped either way */
            }
            if (got == 0)
                return null;
            for (int i = 0; i < got; ++i)
                buffer.Add(chunk[i]);
        }
        return null;
    }

    private static JsonNode? ParseRpcLine(ReadOnlySpan<byte> line)
    {
        foreach (var value in line)
        {
            if (value == 0)
                return null; /* C skipped a line with an embedded NUL */
        }
        try
        {
            return JsonNode.Parse(line);
        }
        catch (JsonException)
        {
            return null;
        }
    }

    /// <summary>Let the child exit, then end it; C waited 250 ms at each step.</summary>
    private static void StopChild(Process process)
    {
        try
        {
            if (!process.WaitForExit(250))
            {
                process.Kill();
                process.WaitForExit(250);
            }
        }
        catch (Exception e) when (e is InvalidOperationException or NotSupportedException)
        {
        }
        finally
        {
            process.Dispose();
        }
    }
}
