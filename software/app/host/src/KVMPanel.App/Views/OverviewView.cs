using KVMPanel.App.Services;
using KVMPanel.Host.Contracts;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace KVMPanel.App.Views;

/// <summary>概览: status cards built from the host's once-a-second "status" event, one full-width card per row.</summary>
public sealed partial class OverviewView : PageView
{
    private readonly StackPanel _cards = new() { Spacing = 12 };
    private readonly TextBlock _usb = Line(), _agent = Line(), _session = Line();
    private readonly TextBlock _metrics = Line(), _hotspot = Line(), _junction = Line(), _admin = Line("", "SubText");
    private readonly TextBlock _llmState = Line(), _llmModel = Line(), _llmNext = Line("", "SubText");
    private readonly Button _llmButton;
    private readonly StackPanel _quota = new() { Spacing = 10 };
    private readonly TextBlock _bclkClock = Line(), _bclkMode = Line();
    private readonly Border _bclkCard;
    private readonly TextBlock _waiting = Line("Host not running; no status yet.", "SubText");
    private string _quotaKey = "";

    public OverviewView(Session session) : base(session)
    {
        Stack.Children.Add(_waiting);
        Stack.Children.Add(_cards);

        var (link, linkBody) = Card("KVMPanel connection", "\uE7F4");
        linkBody.Children.Add(_usb);
        linkBody.Children.Add(_agent);
        linkBody.Children.Add(_session);
        _cards.Children.Add(link);

        var (sampling, samplingBody) = Card("Sampling", "\uE9D9");
        samplingBody.Children.Add(_metrics);
        samplingBody.Children.Add(_hotspot);
        samplingBody.Children.Add(_junction);
        samplingBody.Children.Add(_admin);
        _cards.Children.Add(sampling);

        var (basalt, basaltBody) = Card("Basalt", "\uE99A");
        basaltBody.Children.Add(_llmState);
        basaltBody.Children.Add(_llmModel);
        basaltBody.Children.Add(_llmNext);
        _llmButton = Action("", RunLlmActionAsync, accent: true);
        basaltBody.Children.Add(Buttons(_llmButton));
        _cards.Children.Add(basalt);

        var (quota, quotaBody) = Card("AI usage", "\uE9F9");
        quotaBody.Children.Add(_quota);
        _cards.Children.Add(quota);

        (_bclkCard, var bclkBody) = Card("BCLK", "\uE945");
        bclkBody.Children.Add(_bclkClock);
        bclkBody.Children.Add(_bclkMode);
        _cards.Children.Add(_bclkCard);

        session.StatusChanged += Refresh;
        session.ConnectionChanged += Refresh;
        Refresh();
    }

    private string? LlmAction => Session.Status?.Llm switch
    {
        { State: "offline", CanStart: true } => "start",
        { State: "unloaded" } => "load",
        _ => null,
    };

    private async Task RunLlmActionAsync()
    {
        if (LlmAction is not { } action) return;
        _llmButton.IsEnabled = false;
        try { await Session.LlmActionAsync(action); }
        catch (HostException ex) { Session.Fail(ex.Message.Length > 0 ? ex.Message : "The Basalt action did not finish."); }
    }

    private static string LlmStateText(LlmStatus llm) => llm.State switch
    {
        "offline" => "Offline",
        "unloaded" => "No model loaded",
        "loading" => llm.LoadPercent is { } p ? $"Loading {p:0}%" : "Loading",
        "asleep" => "Asleep",
        "idle" => "Idle",
        "reading" => "Reading",
        "generating" or "decoding" => "Generating",
        var other => other,
    };

    private static string Reset(long? at)
    {
        if (at is not { } when) return "";
        var left = DateTimeOffset.FromUnixTimeSeconds(when) - DateTimeOffset.UtcNow;
        if (left <= TimeSpan.Zero) return "Reset";
        var minutes = (int)Math.Ceiling(left.TotalMinutes);
        return minutes >= 1440 ? $"Resets in {Math.Round(minutes / 1440.0)} d" : minutes >= 60 ? $"Resets in {Math.Round(minutes / 60.0)} h" : $"Resets in {minutes} min";
    }

    private void Refresh()
    {
        var s = Session.Status;
        _waiting.Visibility = Visible(s is null);
        _cards.Visibility = Visible(s is not null);
        if (s is null) return;

        _usb.Text = "USB  " + (s.Usb.Connected ? "Connected" : "Not connected");
        _agent.Text = "Board link  " + (!s.Usb.Connected ? "—" : s.Usb.Peer ? "Board answered" : "Waiting for the board");
        _session.Text = "USB settings  Waiting for USB to reconnect…";
        _session.Visibility = Visible(s.Board.Reconnecting);

        _metrics.Text = $"{s.Sampling.Metrics} metrics sampled, {s.Sampling.Available} available";
        _hotspot.Text = "GPU hotspot  " + (s.Sampling.Hotspots > 0 ? "Reading" : s.Sampling.HotspotAccessDenied ? "Needs administrator rights" : "No reading");
        _junction.Text = "GPU memory junction  " + (s.Sampling.Junctions > 0 ? "Reading" : "No reading");
        _admin.Text = s.Sampling.RyzenAccessDenied ? "Run the host as administrator for the Ryzen sensors." : "";
        _admin.Visibility = Visible(s.Sampling.RyzenAccessDenied);

        _llmState.Text = "State  " + LlmStateText(s.Llm);
        _llmModel.Text = "Model  " + (s.Llm.Model ?? "—");
        _llmNext.Text = s.Llm.NextModel is { } next ? $"Will load  {next}" : "";
        _llmNext.Visibility = Visible(s.Llm.NextModel is not null);
        var action = LlmAction;
        _llmButton.Content = action == "start" ? "Start Basalt" : "Load model";
        _llmButton.Visibility = Visible(action is not null);
        _llmButton.IsEnabled = true;

        var key = string.Join("|", s.Quota.Select(q => q.Provider + "/" + q.Label));
        if (key != _quotaKey)
        {
            _quotaKey = key;
            _quota.Children.Clear();
            if (s.Quota.Count == 0) _quota.Children.Add(Line("No usage data yet.", "SubText"));
            foreach (var _ in s.Quota) _quota.Children.Add(QuotaRow());
        }
        for (var i = 0; i < s.Quota.Count; ++i) Fill((Grid)_quota.Children[i], s.Quota[i]);

        _bclkCard.Visibility = Visible(s.Bclk.Compiled);
        _bclkClock.Text = "CPU BCLK  " + (s.Bclk.SitimeMhz is { } mhz ? $"{mhz:0.000} MHz" : "—");
        _bclkMode.Text = !s.Bclk.Supported ? "Not supported on this PC (MSI MS-7E92 only)"
            : (s.Bclk.Automatic ? "Automatic mode running" : s.Bclk.Armed ? "Adjustment allowed for this run" : "Adjustment not allowed") +
              (s.Bclk.State is { Length: > 0 } state && state != "idle" ? $"  ·  {state}" : "");
    }

    private static Grid QuotaRow()
    {
        var grid = new Grid { RowSpacing = 4, ColumnSpacing = 8 };
        grid.ColumnDefinitions.Add(new() { Width = new(1, GridUnitType.Star) });
        grid.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        grid.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        grid.RowDefinitions.Add(new() { Height = GridLength.Auto });
        grid.RowDefinitions.Add(new() { Height = GridLength.Auto });
        var name = Line();
        var value = Line("", "StrongText");
        var bar = new ProgressBar { Maximum = 100, Background = Look.Get("FLine"), Foreground = Look.Get("FAccent") };
        var reset = Line("", "SubText");
        Grid.SetColumn(reset, 1);
        Grid.SetColumn(value, 2);
        Grid.SetRow(bar, 1);
        Grid.SetColumnSpan(bar, 3);
        grid.Children.Add(name);
        grid.Children.Add(value);
        grid.Children.Add(bar);
        grid.Children.Add(reset);
        return grid;
    }

    private static void Fill(Grid row, QuotaWindow q)
    {
        ((TextBlock)row.Children[0]).Text = (q.Provider switch { "codex" => "Codex", "claude" => "Claude", var p => p }) + "  " + q.Label;
        ((TextBlock)row.Children[1]).Text = q.UsedPercent is { } used ? $"{used:0}%" : "—";
        var bar = (ProgressBar)row.Children[2];
        bar.Value = Math.Clamp(q.UsedPercent ?? 0, 0, 100);
        bar.Foreground = Look.Get(q.UsedPercent >= 90 ? "FHot" : "FAccent");
        ((TextBlock)row.Children[3]).Text = Reset(q.ResetAt);
    }
}
