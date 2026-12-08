// Adapted from Fantec (MIT License, Copyright (c) 2026 Fantec contributors).

using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.Json.Serialization.Metadata;
using KVMPanel.Host.Contracts;
using Microsoft.UI.Dispatching;

namespace KVMPanel.App.Services;

/// <summary>Owns the host connection and republishes its events on the UI thread.</summary>
public sealed class Session(IHostClient client, DispatcherQueue queue, bool demo)
{
    public IHostClient Client { get; } = client;
    public bool Demo { get; } = demo;
    public bool Connected { get; private set; }
    public Status? Status { get; private set; }
    public UpdateProgress? Update { get; private set; }

    public event Action? ConnectionChanged;
    public event Action? StatusChanged;
    public event Action? UpdateChanged;
    /// <summary>A failed request a page does not show itself.</summary>
    public event Action<string>? Failed;

    private static ContractsJsonContext Json => ContractsJsonContext.Default;

    public void Start()
    {
        Client.ConnectionChanged += c => queue.TryEnqueue(() =>
        {
            Connected = c;
            if (!c) Status = null;
            ConnectionChanged?.Invoke();
        });
        Client.StatusReceived += s => queue.TryEnqueue(() =>
        {
            Status = s;
            StatusChanged?.Invoke();
        });
        Client.UpdateReceived += u => queue.TryEnqueue(() =>
        {
            Update = u;
            UpdateChanged?.Invoke();
        });
        Client.Start();
    }

    public void Fail(string message) => Failed?.Invoke(message);

    /// <summary>A request whose result is read as <typeparamref name="T"/>.</summary>
    public async Task<T?> CallAsync<T>(string method, JsonTypeInfo<T> result, JsonElement? parameters = null)
    {
        var element = await Client.CallAsync(method, parameters);
        return element is { } value ? value.Deserialize(result) : default;
    }

    public Task<JsonElement?> CallAsync(string method, JsonElement? parameters = null) => Client.CallAsync(method, parameters);

    public static JsonElement Element<T>(T value, JsonTypeInfo<T> type) => JsonSerializer.SerializeToElement(value, type);

    public Task<HostSettings?> GetSettingsAsync() => CallAsync(PipeProtocol.Methods.SettingsGet, Json.HostSettings);

    public Task<HostSettings?> SetSettingsAsync(HostSettings settings) =>
        CallAsync(PipeProtocol.Methods.SettingsSet, Json.HostSettings, Element(settings, Json.HostSettings));

    public Task<DisplayInfo[]?> DisplaysAsync() => CallAsync(PipeProtocol.Methods.DisplaysList, Json.DisplayInfoArray);

    public Task<string[]?> ModelsAsync() => CallAsync(PipeProtocol.Methods.LlmModels, Json.StringArray);

    public Task LlmActionAsync(string action) =>
        CallAsync(PipeProtocol.Methods.LlmAction, Element(new LlmActionParams(action), Json.LlmActionParams));

    /// <summary>A board JSON-RPC call; the host adds the login token. Returns the board's own reply.</summary>
    public async Task<JsonNode?> BoardAsync(string method, JsonObject? parameters = null)
    {
        JsonElement? args = parameters is null ? null : JsonDocument.Parse(parameters.ToJsonString()).RootElement.Clone();
        var reply = await CallAsync(PipeProtocol.Methods.BoardCall, Element(new BoardCallParams(method, args), Json.BoardCallParams));
        return reply is { } value ? JsonNode.Parse(value.GetRawText()) : null;
    }

    public Task<BclkView?> BclkAsync() => CallAsync(PipeProtocol.Methods.BclkGet, Json.BclkView);

    public Task<BclkView?> BclkConfigureAsync(BclkConfigureParams p) =>
        CallAsync(PipeProtocol.Methods.BclkConfigure, Json.BclkView, Element(p, Json.BclkConfigureParams));

    public Task<BclkView?> BclkActionAsync(string action, uint? target = null) =>
        CallAsync(PipeProtocol.Methods.BclkAction, Json.BclkView, Element(new BclkActionParams(action, target), Json.BclkActionParams));
}
