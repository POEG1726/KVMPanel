// Adapted from Fantec (MIT License, Copyright (c) 2026 Fantec contributors).

using System.Collections.Concurrent;
using System.Diagnostics;
using System.IO.Pipes;
using System.Security.Principal;
using System.Text;
using System.Text.Json;
using System.Threading.Channels;
using KVMPanel.Host.Contracts;

namespace KVMPanel.App.Services;

/// <summary>A failed request: the protocol error code and the host's Chinese message.</summary>
public sealed class HostException(string code, string message) : Exception(message)
{
    public string Code { get; } = code;
}

/// <summary>The window's only way to the background host: the pipe, or the in-process demo host.</summary>
public interface IHostClient : IAsyncDisposable
{
    bool IsConnected { get; }
    event Action<bool>? ConnectionChanged;
    event Action<Status>? StatusReceived;
    event Action<UpdateProgress>? UpdateReceived;

    /// <summary>Starts connecting; it keeps trying until disposed.</summary>
    void Start();

    /// <summary>One request; the result element, or null for a null result. Throws <see cref="HostException"/>.</summary>
    Task<JsonElement?> CallAsync(string method, JsonElement? parameters, CancellationToken ct = default);
}

/// <summary>
/// Client of the host's named pipe: one JSON object per line, requests answered by id, "status" and "update" events
/// pushed by the host. When the first connection does not come within 1 s, KVMPanel.Host.exe next to the app is started.
/// </summary>
public sealed class HostClient(string pipeName = PipeProtocol.PipeName) : IHostClient
{
    private const int FirstWaitMs = 1000;
    private readonly object gate = new();
    private readonly CancellationTokenSource lifetime = new();
    private readonly Channel<Action> notifications = Channel.CreateUnbounded<Action>();
    private Connection? current;
    private Task? worker, events;
    private long nextId;
    private bool disposed, hostStarted;

    public bool IsConnected => Volatile.Read(ref current) is not null;
    public event Action<bool>? ConnectionChanged;
    public event Action<Status>? StatusReceived;
    public event Action<UpdateProgress>? UpdateReceived;

    public void Start()
    {
        lock (gate)
        {
            ObjectDisposedException.ThrowIf(disposed, this);
            worker ??= Task.Run(RunAsync);
            events ??= Task.Run(DispatchAsync);
        }
    }

    private async Task RunAsync()
    {
        var ct = lifetime.Token;
        while (!ct.IsCancellationRequested)
        {
            using var pipe = new NamedPipeClientStream(".", pipeName, PipeDirection.InOut, PipeOptions.Asynchronous,
                TokenImpersonationLevel.Impersonation);
            Connection? connection = null;
            try
            {
                try { await pipe.ConnectAsync(FirstWaitMs, ct).ConfigureAwait(false); }
                catch (TimeoutException) when (!hostStarted)
                {
                    hostStarted = true;
                    StartHost();
                    await pipe.ConnectAsync(5000, ct).ConfigureAwait(false);
                }
                hostStarted = true;          // the host ran once; after "退出后台" the window waits instead of restarting it
                using var reader = new StreamReader(pipe, Encoding.UTF8, false, leaveOpen: true);
                using var writer = new StreamWriter(pipe, new UTF8Encoding(false), leaveOpen: true) { AutoFlush = true };
                connection = new Connection(writer);
                lock (gate)
                {
                    current = connection;
                    notifications.Writer.TryWrite(() => Invoke(ConnectionChanged, true));
                }
                while (await reader.ReadLineAsync(ct).ConfigureAwait(false) is { } line)
                    Receive(connection, line);
            }
            catch (Exception ex) when (ex is IOException or TimeoutException or UnauthorizedAccessException
                or OperationCanceledException or JsonException)
            {
                // The next connection uses a fresh stream. An uncertain write is never replayed.
            }
            finally
            {
                lock (gate)
                {
                    if (connection is not null && ReferenceEquals(current, connection))
                    {
                        current = null;
                        notifications.Writer.TryWrite(() => Invoke(ConnectionChanged, false));
                    }
                }
                connection?.Fail();
            }
            try { await Task.Delay(500, ct).ConfigureAwait(false); }
            catch (OperationCanceledException) { break; }
        }
    }

    /// <summary>Starts the background host from the app's own folder, tray only.</summary>
    private static void StartHost()
    {
        var host = Path.Combine(AppContext.BaseDirectory, "KVMPanel.Host.exe");
        if (!File.Exists(host)) return;      // the window then shows that the host is not running
        try { Process.Start(new ProcessStartInfo(host, "--tray") { UseShellExecute = false })?.Dispose(); }
        catch (System.ComponentModel.Win32Exception) { }
    }

    private void Receive(Connection connection, string line)
    {
        using var document = JsonDocument.Parse(line);
        var root = document.RootElement;
        if (root.TryGetProperty("event", out _))
        {
            var message = root.Deserialize(ContractsJsonContext.Default.PipeEvent);
            if (message is null) return;
            var data = message.Data.Clone();
            switch (message.Event)
            {
                case PipeProtocol.Events.Status:
                    if (data.Deserialize(ContractsJsonContext.Default.Status) is { } status)
                        notifications.Writer.TryWrite(() => Invoke(StatusReceived, status));
                    break;
                case PipeProtocol.Events.Update:
                    if (data.Deserialize(ContractsJsonContext.Default.UpdateProgress) is { } update)
                        notifications.Writer.TryWrite(() => Invoke(UpdateReceived, update));
                    break;
            }
            return;
        }
        var response = root.Deserialize(ContractsJsonContext.Default.PipeResponse);
        if (response is not null && connection.Pending.TryRemove(response.Id, out var reply))
            reply.TrySetResult(response with { Result = response.Result?.Clone() });
    }

    private async Task DispatchAsync()
    {
        await foreach (var action in notifications.Reader.ReadAllAsync().ConfigureAwait(false))
        {
            try { action(); }
            catch (JsonException) { }
        }
    }

    private static void Invoke<T>(Action<T>? subscribers, T value)
    {
        if (subscribers is null) return;
        foreach (Action<T> subscriber in subscribers.GetInvocationList())
        {
            try { subscriber(value); }
            catch (Exception) { }
        }
    }

    private static HostException Disconnected() => new(PipeProtocol.Errors.Unavailable, "Host is not running.");

    public async Task<JsonElement?> CallAsync(string method, JsonElement? parameters, CancellationToken ct = default)
    {
        var connection = Volatile.Read(ref current) ?? throw Disconnected();
        var id = Interlocked.Increment(ref nextId);
        var pending = new TaskCompletionSource<PipeResponse>(TaskCreationOptions.RunContinuationsAsynchronously);
        connection.Pending[id] = pending;
        try
        {
            await connection.WriteGate.WaitAsync(ct).ConfigureAwait(false);
            try
            {
                if (connection.Closed) throw Disconnected();
                var line = JsonSerializer.Serialize(new PipeRequest(id, method, parameters), ContractsJsonContext.Default.PipeRequest);
                await connection.Writer.WriteLineAsync(line.AsMemory(), lifetime.Token).ConfigureAwait(false);
            }
            finally { connection.WriteGate.Release(); }

            var response = await pending.Task.WaitAsync(ct).ConfigureAwait(false);
            if (!response.Ok)
                throw new HostException(response.Error ?? PipeProtocol.Errors.Failed, response.Message ?? "");
            return response.Result is { ValueKind: not JsonValueKind.Null } result ? result : null;
        }
        catch (Exception ex) when (ex is IOException or ObjectDisposedException) { throw Disconnected(); }
        finally { connection.Pending.TryRemove(id, out _); }
    }

    public async ValueTask DisposeAsync()
    {
        Task? task;
        lock (gate)
        {
            if (disposed) return;
            disposed = true;
            lifetime.Cancel();
            task = worker;
        }
        if (task is not null) await task.ConfigureAwait(false);
        notifications.Writer.TryComplete();
        lifetime.Dispose();
    }

    private sealed class Connection(StreamWriter writer)
    {
        private int closed;
        public bool Closed => Volatile.Read(ref closed) != 0;
        public StreamWriter Writer { get; } = writer;
        public SemaphoreSlim WriteGate { get; } = new(1);
        public ConcurrentDictionary<long, TaskCompletionSource<PipeResponse>> Pending { get; } = new();

        public void Fail()
        {
            Interlocked.Exchange(ref closed, 1);
            foreach (var reply in Pending.Values) reply.TrySetException(Disconnected());
        }
    }
}
