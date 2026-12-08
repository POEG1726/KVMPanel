// Adapted from Fantec (MIT License, Copyright (c) 2026 Fantec contributors).

using KVMPanel.App.Services;
using Microsoft.UI.Xaml;
using Microsoft.Windows.AppLifecycle;

namespace KVMPanel.App;

public partial class App : Application
{
    public static Window Window { get; private set; } = null!;

    public App()
    {
        InitializeComponent();
        UnhandledException += (_, e) => Crash(e.Exception);
        AppDomain.CurrentDomain.UnhandledException += (_, e) => Crash(e.ExceptionObject as Exception);
    }

    private static void Crash(Exception? error)
    {
        try
        {
            var folder = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "KVMPanel");
            Directory.CreateDirectory(folder);
            File.WriteAllText(Path.Combine(folder, "app-crash.log"), $"{DateTimeOffset.Now:O}{Environment.NewLine}{error}");
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }

    protected override async void OnLaunched(LaunchActivatedEventArgs args)
    {
        var options = Options.Parse(Environment.GetCommandLineArgs());
        if (!options.Demo)
        {
            // One window: a second launch (the tray, the start menu) brings the first one forward.
            var main = AppInstance.FindOrRegisterForKey("main");
            if (!main.IsCurrent)
            {
                await main.RedirectActivationToAsync(AppInstance.GetCurrent().GetActivatedEventArgs());
                Environment.Exit(0);
            }
            main.Activated += (_, _) => Window.DispatcherQueue.TryEnqueue(((MainWindow)Window).BringToFront);
        }
        IHostClient client = options.Demo ? new DemoHost() : new HostClient();
        Window = new MainWindow(client, options);
        Window.Activate();
    }
}

/// <summary>Command line: "--demo" runs on an in-process fake host; "--shots dir" saves every page as PNG, then exits.</summary>
public sealed record Options(bool Demo, string? Shots)
{
    public static Options Parse(string[] args)
    {
        var index = Array.IndexOf(args, "--shots");
        var shots = index > 0 && index + 1 < args.Length ? args[index + 1] : null;
        return new Options(args.Contains("--demo"), shots);
    }
}
