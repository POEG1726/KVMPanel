using KVMPanel.App.Controls;
using KVMPanel.App.Services;
using KVMPanel.Host.Contracts;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace KVMPanel.App.Views;

/// <summary>概览: status cards built from the host's once-a-second "status" event.</summary>
public sealed partial class OverviewView : PageView
{
    private readonly CardGrid _grid = new() { MinItemWidth = 300 };
    private readonly TextBlock _usb = Line(), _agent = Line(), _session = Line();
    private readonly TextBlock _metrics = Line(), _hotspot = Line(), _junction = Line(), _admin = Line("", "SubText");
    private readonly TextBlock _llmState = Line(), _llmModel = Line(), _llmNext = Line("", "SubText");
    private readonly Button _llmButton;
    private readonly StackPanel _quota = new() { Spacing = 10 };
    private readonly TextBlock _bclkClock = Line(), _bclkMode = Line();
    private readonly Border _bclkCard;
    private readonly TextBlock _waiting = Line("后台未运行，暂无状态。", "SubText");
    private string _quotaKey = "";

    public OverviewView(Session session) : base(session, maxWidth: 1100)
    {
        Stack.HorizontalAlignment = HorizontalAlignment.Stretch;
        Stack.Children.Add(_waiting);
        Stack.Children.Add(_grid);

        var (link, linkBody) = Card("KVMPanel 连接", "\uE7F4", 0);
        linkBody.Children.Add(_usb);
        linkBody.Children.Add(_agent);
        linkBody.Children.Add(_session);
        _grid.Children.Add(link);

        var (sampling, samplingBody) = Card("采样", "\uE9D9", 0);
        samplingBody.Children.Add(_metrics);
        samplingBody.Children.Add(_hotspot);
        samplingBody.Children.Add(_junction);
        samplingBody.Children.Add(_admin);
        _grid.Children.Add(sampling);

        var (basalt, basaltBody) = Card("Basalt", "\uE99A", 0);
        basaltBody.Children.Add(_llmState);
        basaltBody.Children.Add(_llmModel);
        basaltBody.Children.Add(_llmNext);
        _llmButton = Action("", RunLlmActionAsync, accent: true);
        basaltBody.Children.Add(Buttons(_llmButton));
        _grid.Children.Add(basalt);

        var (quota, quotaBody) = Card("AI 用量", "\uE9F9", 0);
        quotaBody.Children.Add(_quota);
        _grid.Children.Add(quota);

        (_bclkCard, var bclkBody) = Card("BCLK", "\uE945", 0);
        bclkBody.Children.Add(_bclkClock);
        bclkBody.Children.Add(_bclkMode);
        _grid.Children.Add(_bclkCard);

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
        catch (HostException ex) { Session.Fail(ex.Message.Length > 0 ? ex.Message : "Basalt 操作未完成。"); }
    }

    private static string LlmStateText(LlmStatus llm) => llm.State switch
    {
        "offline" => "离线",
        "unloaded" => "未加载模型",
        "loading" => llm.LoadPercent is { } p ? $"正在加载 {p:0}%" : "正在加载",
        "asleep" => "休眠",
        "idle" => "空闲",
        "reading" => "正在读取",
        "generating" or "decoding" => "正在生成",
        var other => other,
    };

    private static string Reset(long? at)
    {
        if (at is not { } when) return "";
        var left = DateTimeOffset.FromUnixTimeSeconds(when) - DateTimeOffset.UtcNow;
        if (left <= TimeSpan.Zero) return "已重置";
        var minutes = (int)Math.Ceiling(left.TotalMinutes);
        return minutes >= 1440 ? $"{Math.Round(minutes / 1440.0)} 天后重置" : minutes >= 60 ? $"{Math.Round(minutes / 60.0)} 小时后重置" : $"{minutes} 分钟后重置";
    }

    private void Refresh()
    {
        var s = Session.Status;
        _waiting.Visibility = Visible(s is null);
        _grid.Visibility = Visible(s is not null);
        if (s is null) return;

        _usb.Text = "USB  " + (s.Usb.Connected ? "已连接" : "未连接");
        _agent.Text = "主机代理  " + (!s.Usb.Connected ? "—" : s.Usb.Peer ? "板端已响应" : "等待板端响应");
        _session.Text = "板端会话  " + (s.Board.Reconnecting ? "正在等待 USB 重连…"
            : s.Board.NeedsPasswordChange ? "需修改出厂密码"
            : s.Board.LoggedIn ? "已登录" : "未登录");

        _metrics.Text = $"采集 {s.Sampling.Metrics} 项，可用 {s.Sampling.Available} 项";
        _hotspot.Text = "核心热点  " + (s.Sampling.Hotspots > 0 ? "有读数" : s.Sampling.HotspotAccessDenied ? "需管理员权限" : "无可用读数");
        _junction.Text = "显存结温  " + (s.Sampling.Junctions > 0 ? "有读数" : "无可用读数");
        _admin.Text = s.Sampling.RyzenAccessDenied ? "Ryzen 传感器需以管理员身份运行后台。" : "";
        _admin.Visibility = Visible(s.Sampling.RyzenAccessDenied);

        _llmState.Text = "状态  " + LlmStateText(s.Llm);
        _llmModel.Text = "模型  " + (s.Llm.Model ?? "—");
        _llmNext.Text = s.Llm.NextModel is { } next ? $"将加载  {next}" : "";
        _llmNext.Visibility = Visible(s.Llm.NextModel is not null);
        var action = LlmAction;
        _llmButton.Content = action == "start" ? "启动 Basalt" : "加载模型";
        _llmButton.Visibility = Visible(action is not null);
        _llmButton.IsEnabled = true;

        var key = string.Join("|", s.Quota.Select(q => q.Provider + "/" + q.Label));
        if (key != _quotaKey)
        {
            _quotaKey = key;
            _quota.Children.Clear();
            if (s.Quota.Count == 0) _quota.Children.Add(Line("暂无用量数据。", "SubText"));
            foreach (var _ in s.Quota) _quota.Children.Add(QuotaRow());
        }
        for (var i = 0; i < s.Quota.Count; ++i) Fill((Grid)_quota.Children[i], s.Quota[i]);

        _bclkCard.Visibility = Visible(s.Bclk.Compiled);
        _bclkClock.Text = "CPU BCLK  " + (s.Bclk.SitimeMhz is { } mhz ? $"{mhz:0.000} MHz" : "—");
        _bclkMode.Text = !s.Bclk.Supported ? "本机不支持（仅 MSI MS-7E92）"
            : (s.Bclk.Automatic ? "自动模式运行中" : s.Bclk.Armed ? "本次运行允许调节" : "调节未授权") +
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
