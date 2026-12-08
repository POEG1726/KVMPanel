// Adapted from Fantec (MIT License, Copyright (c) 2026 Fantec contributors).

using System.Reflection;
using KVMPanel.App.Services;
using KVMPanel.Host.Contracts;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media.Imaging;

namespace KVMPanel.App.Views;

/// <summary>关于: version, build and quitting the background host.</summary>
public sealed partial class AboutView : PageView
{
    public AboutView(Session session) : base(session)
    {
        var about = Section("KVMPanel");
        var head = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 14 };
        head.Children.Add(new Image { Width = 56, Height = 56, Source = new BitmapImage(new Uri(Path.Combine(AppContext.BaseDirectory, "Assets", "kvmpanel-256.png"))) });
        var text = new StackPanel { Spacing = 2, VerticalAlignment = VerticalAlignment.Center };
        text.Children.Add(Line($"KVMPanel 上位机 {Assembly.GetExecutingAssembly().GetName().Version?.ToString(3)}", "TitleText"));
        var build = Assembly.GetExecutingAssembly().GetCustomAttributes<AssemblyMetadataAttribute>().FirstOrDefault(a => a.Key == "BuildId")?.Value;
        var buildText = Line("构建 " + (string.IsNullOrWhiteSpace(build) ? "未知" : build.Trim()), "SubText");
        buildText.IsTextSelectionEnabled = true;
        text.Children.Add(buildText);
        head.Children.Add(text);
        about.Children.Add(head);
        about.Children.Add(Line("IP KVM 与机箱副屏的 Windows 上位机。窗口只是设置界面，采样、USB 和副屏卡片由后台 KVMPanel.Host 运行。", "SubText"));
        if (session.Demo) about.Children.Add(Line("当前为演示模式：数据来自内置的假后台，不访问任何硬件。", "SubText"));
        about.Children.Add(Line("界面样式改编自 Fantec（MIT 许可）。", "SubText"));

        var host = Section("后台", "\uE7E8");
        host.Children.Add(Line("退出后台会停止采样、USB 通讯和副屏卡片，直到再次打开本窗口或托盘程序。", "SubText"));
        host.Children.Add(Buttons(Action("退出后台", QuitAsync)));
    }

    private async Task QuitAsync()
    {
        if (!await Dialogs.ConfirmAsync(XamlRoot, "退出后台", "确定退出 KVMPanel 后台？", "退出")) return;
        try { await Session.CallAsync(PipeProtocol.Methods.AppQuit); }
        catch (HostException ex) { ShowError(ex.Message.Length > 0 ? ex.Message : "后台未运行。"); }
    }
}
