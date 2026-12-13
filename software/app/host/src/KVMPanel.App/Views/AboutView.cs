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
        text.Children.Add(Line($"KVMPanel Host {Assembly.GetExecutingAssembly().GetName().Version?.ToString(3)}", "TitleText"));
        var build = Assembly.GetExecutingAssembly().GetCustomAttributes<AssemblyMetadataAttribute>().FirstOrDefault(a => a.Key == "BuildId")?.Value;
        var buildText = Line("Build " + (string.IsNullOrWhiteSpace(build) ? "unknown" : build.Trim()), "SubText");
        buildText.IsTextSelectionEnabled = true;
        text.Children.Add(buildText);
        head.Children.Add(text);
        about.Children.Add(head);
        about.Children.Add(Line("Windows companion for the IP KVM and the case dashboard. This window is only for settings; sampling, USB and the dashboard cards run in the KVMPanel.Host background process.", "SubText"));
        if (session.Demo) about.Children.Add(Line("Demo mode: data comes from a built-in fake host; no hardware is accessed.", "SubText"));
        about.Children.Add(Line("UI style adapted from Fantec (MIT license).", "SubText"));

        var host = Section("Background host", "\uE7E8");
        host.Children.Add(Line("Quitting the host stops sampling, USB communication and the dashboard cards until this window or the tray app is opened again.", "SubText"));
        host.Children.Add(Buttons(Action("Quit host", QuitAsync)));
    }

    private async Task QuitAsync()
    {
        if (!await Dialogs.ConfirmAsync(XamlRoot, "Quit host", "Quit the KVMPanel host?", "Quit")) return;
        try { await Session.CallAsync(PipeProtocol.Methods.AppQuit); }
        catch (HostException ex) { ShowError(ex.Message.Length > 0 ? ex.Message : "Host is not running."); }
    }
}
