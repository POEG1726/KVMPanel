// Adapted from Fantec (MIT License, Copyright (c) 2026 Fantec contributors).
// The accept loop, per-session writer channel and pipe ACL follow Fantec.Service/ServiceHost.cs.

using System.IO.Pipes;
using System.Security.AccessControl;
using System.Security.Principal;
using System.Text;
using System.Text.Json;
using System.Threading.Channels;
using KVMPanel.Host.Contracts;

namespace KVMPanel.Host.Core.Pipe;

/// <summary>Answers one request. Throw <see cref="PipeException"/> for an error reply.</summary>
public interface IPipeHandler
{
    Task<JsonElement?> HandleAsync(string method, JsonElement? parameters, CancellationToken ct);
}

public sealed class PipeException(string code, string message) : Exception(message)
{
    public string Code { get; } = code;
}

/// <summary>
/// The window's named pipe: one JSON object per line. Requests run concurrently (a board call can take seconds
/// while status events keep flowing); each reply carries its request id.
/// </summary>
public sealed class PipeServer : IDisposable
{
    private readonly string pipeName;
    private readonly IPipeHandler handler;
    private readonly Func<PipeEvent?>? greeting;
    private readonly PipeSecurity security = MakeSecurity();
    private readonly Lock gate = new();
    private readonly HashSet<Session> sessions = [];
    private readonly CancellationTokenSource lifetime = new();

    /// <param name="greeting">An event sent to each new client first, such as the current status.</param>
    public PipeServer(IPipeHandler handler, string pipeName = PipeProtocol.PipeName, Func<PipeEvent?>? greeting = null)
    {
        this.handler = handler;
        this.pipeName = pipeName;
        this.greeting = greeting;
    }

    public int ClientCount
    {
        get { lock (gate) return sessions.Count; }
    }

    // The signed-in user, SYSTEM and administrators only: the window runs as the same user as the host.
    private static PipeSecurity MakeSecurity()
    {
        using var identity = WindowsIdentity.GetCurrent();
        var security = new PipeSecurity();
        security.SetAccessRuleProtection(true, false);
        SecurityIdentifier[] owners = [identity.User!, new(WellKnownSidType.LocalSystemSid, null), new(WellKnownSidType.BuiltinAdministratorsSid, null)];
        foreach (var sid in owners)
            security.AddAccessRule(new PipeAccessRule(sid, PipeAccessRights.FullControl, AccessControlType.Allow));
        return security;
    }

    public async Task RunAsync()
    {
        var ct = lifetime.Token;
        try
        {
            while (!ct.IsCancellationRequested)
            {
                var pipe = NamedPipeServerStreamAcl.Create(pipeName, PipeDirection.InOut,
                    NamedPipeServerStream.MaxAllowedServerInstances, PipeTransmissionMode.Byte, PipeOptions.Asynchronous,
                    0, 0, security);
                try { await pipe.WaitForConnectionAsync(ct).ConfigureAwait(false); }
                catch { await pipe.DisposeAsync().ConfigureAwait(false); throw; }
                var session = new Session(pipe, ct);
                lock (gate) sessions.Add(session);
                if (greeting?.Invoke() is { } hello)
                    session.Send(Serialize(hello));
                _ = Task.Run(() => RunSessionAsync(session));
            }
        }
        catch (OperationCanceledException) when (ct.IsCancellationRequested) { }
    }

    /// <summary>Send an event to every connected window.</summary>
    public void Broadcast(PipeEvent message)
    {
        Session[] targets;
        lock (gate)
        {
            if (sessions.Count == 0)
                return;
            targets = [.. sessions];
        }
        var line = Serialize(message);
        foreach (var session in targets)
            session.Send(line);
    }

    public void Dispose()
    {
        lifetime.Cancel();
        Session[] open;
        lock (gate) open = [.. sessions];
        foreach (var session in open)
            session.Stop.Cancel();
    }

    private static string Serialize(PipeEvent message) =>
        JsonSerializer.Serialize(message, ContractsJsonContext.Default.PipeEvent);

    private async Task RunSessionAsync(Session session)
    {
        using var pipe = session.Pipe;
        using var stop = session.Stop;
        var ct = stop.Token;
        using var reader = new StreamReader(pipe, Encoding.UTF8, false, leaveOpen: true);
        using var writer = new StreamWriter(pipe, new UTF8Encoding(false), leaveOpen: true) { AutoFlush = true };
        var output = WriteAsync();
        try
        {
            while (await reader.ReadLineAsync(ct).ConfigureAwait(false) is { } line)
            {
                PipeRequest? request;
                try { request = JsonSerializer.Deserialize(line, ContractsJsonContext.Default.PipeRequest); }
                catch (JsonException) { break; }
                if (request is null)
                    break;
                _ = AnswerAsync(session, request, ct);
            }
        }
        catch (Exception ex) when (ex is IOException or OperationCanceledException or ObjectDisposedException) { }
        finally
        {
            lock (gate) sessions.Remove(session);
            stop.Cancel();
            await output.ConfigureAwait(false);
        }

        async Task WriteAsync()
        {
            try
            {
                await foreach (var text in session.Lines.Reader.ReadAllAsync(ct).ConfigureAwait(false))
                    await writer.WriteLineAsync(text.AsMemory(), ct).ConfigureAwait(false);
            }
            catch (Exception ex) when (ex is IOException or OperationCanceledException or ObjectDisposedException) { }
            finally { stop.Cancel(); }
        }
    }

    private async Task AnswerAsync(Session session, PipeRequest request, CancellationToken ct)
    {
        PipeResponse reply;
        try
        {
            var result = await handler.HandleAsync(request.Method, request.Params, ct).ConfigureAwait(false);
            reply = new PipeResponse(request.Id, true, result);
        }
        catch (PipeException ex)
        {
            reply = new PipeResponse(request.Id, false, null, ex.Code, ex.Message);
        }
        catch (OperationCanceledException) when (ct.IsCancellationRequested)
        {
            return;
        }
        catch (JsonException)
        {
            reply = new PipeResponse(request.Id, false, null, PipeProtocol.Errors.BadParams, "Invalid request parameters.");
        }
        catch (Exception ex)
        {
            reply = new PipeResponse(request.Id, false, null, PipeProtocol.Errors.Failed, ex.Message);
        }
        session.Send(JsonSerializer.Serialize(reply, ContractsJsonContext.Default.PipeResponse));
    }

    private sealed class Session(NamedPipeServerStream pipe, CancellationToken lifetime)
    {
        public NamedPipeServerStream Pipe { get; } = pipe;
        public CancellationTokenSource Stop { get; } = CancellationTokenSource.CreateLinkedTokenSource(lifetime);
        public Channel<string> Lines { get; } = Channel.CreateUnbounded<string>(new UnboundedChannelOptions { SingleReader = true });

        public void Send(string line) => Lines.Writer.TryWrite(line);
    }
}
