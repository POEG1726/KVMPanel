// Adapted from Fantec (MIT License, Copyright (c) 2026 Fantec contributors): the hidden window, tray icon,
// TaskbarCreated handling and popup menu follow Fantec.Tray/Program.cs. Menu and tip text follow the old main.c.

using System.Runtime.InteropServices;
using static KVMPanel.Host.Native;

namespace KVMPanel.Host;

/// <summary>One extra tray menu entry; <see cref="Text"/> null is a separator.</summary>
internal sealed record TrayItem(int Id, string? Text, bool Enabled = true);

/// <summary>What the tray asks of the running host. Called on the tray (UI) thread.</summary>
internal interface ITrayOwner
{
    string Tip();
    IReadOnlyList<TrayItem> ExtraItems();
    void Command(int id);
    void OpenWindow();
}

/// <summary>The notification-area icon and its hidden window. <see cref="Run"/> owns the calling thread's message loop.</summary>
internal static class Tray
{
    private const uint TrayMessage = WM_APP + 1, RefreshMessage = WM_APP + 2;
    internal const uint OpenMessage = WM_APP + 3;
    private const uint IconId = 1;
    private const int OpenCommand = 1, ExitCommand = 2;
    internal const string WindowClass = "KVMPanelTelemetry";

    private static ITrayOwner owner = null!;
    private static nint hwnd, icon;
    private static uint taskbarCreated;
    private static string tip = "";

    /// <summary>Show the icon and pump messages until <see cref="Quit"/>.</summary>
    internal static unsafe void Run(ITrayOwner trayOwner)
    {
        owner = trayOwner;
        var instance = GetModuleHandle(0);
        fixed (char* name = WindowClass)
        {
            var cls = new WNDCLASSEX { Size = (uint)sizeof(WNDCLASSEX), WndProc = &WndProc, Instance = instance, ClassName = name };
            RegisterClassEx(&cls);
        }
        taskbarCreated = RegisterWindowMessage("TaskbarCreated");
        hwnd = CreateWindowEx(0, WindowClass, "KVMPanel", 0, 0, 0, 0, 0, 0, 0, instance, 0);   // not message-only: it must get TaskbarCreated
        // The exe's own icon (assets/kvmpanel.ico, resource 32512) at the small-icon size; shared, so never destroyed.
        icon = LoadImage(instance, 32512, 1, GetSystemMetrics(49), GetSystemMetrics(50), 0x8000);
        tip = "KVMPanel telemetry";
        Send(NIM_ADD, tip);
        while (GetMessage(out var message, 0, 0, 0) > 0)
            DispatchMessage(message);
        Send(NIM_DELETE, "");
    }

    /// <summary>Recompute the tip; safe from any thread.</summary>
    internal static void Refresh() => PostMessage(hwnd, RefreshMessage, 0, 0);

    /// <summary>Another start of the host asked for the window; safe from any thread.</summary>
    internal static void Open() => PostMessage(hwnd, OpenMessage, 0, 0);

    /// <summary>End the message loop; safe from any thread.</summary>
    internal static void Quit() => PostMessage(hwnd, WM_DESTROY, 0, 0);

    /// <summary>The running host's tray window, for a second start to signal.</summary>
    internal static nint Find() => FindWindow(WindowClass, null);

    [UnmanagedCallersOnly]
    private static nint WndProc(nint window, uint message, nint w, nint l)
    {
        if (message == taskbarCreated && taskbarCreated != 0)
        {
            Send(NIM_ADD, tip);
            return 0;
        }
        try
        {
            switch (message)
            {
                case TrayMessage:
                    if ((uint)l == WM_LBUTTONDBLCLK) owner.OpenWindow();
                    else if ((uint)l is WM_RBUTTONUP or WM_CONTEXTMENU) ShowMenu();
                    return 0;
                case RefreshMessage:
                    var next = owner.Tip();
                    if (next != tip) { tip = next; Send(NIM_MODIFY, tip); }
                    return 0;
                case OpenMessage:
                    owner.OpenWindow();
                    return 0;
                case WM_DESTROY:
                    PostQuitMessage(0);
                    return 0;
            }
        }
        catch (Exception)
        {
            return 0;      // an exception must not cross the native boundary
        }
        return DefWindowProc(window, message, w, l);
    }

    private static void ShowMenu()
    {
        var menu = CreatePopupMenu();
        AppendMenu(menu, MF_STRING, OpenCommand, "Open KVMPanel");
        var extra = owner.ExtraItems();
        if (extra.Count > 0)
        {
            AppendMenu(menu, MF_SEPARATOR, 0, null);
            foreach (var item in extra)
                AppendMenu(menu, item.Text is null ? MF_SEPARATOR : MF_STRING | (item.Enabled ? 0 : MF_GRAYED), (nuint)item.Id, item.Text);
        }
        AppendMenu(menu, MF_SEPARATOR, 0, null);
        AppendMenu(menu, MF_STRING, ExitCommand, "Exit");

        GetCursorPos(out var point);
        SetForegroundWindow(hwnd);
        var choice = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD, point.X, point.Y, 0, hwnd, 0);
        PostMessage(hwnd, 0, 0, 0);
        DestroyMenu(menu);

        switch (choice)
        {
            case 0: break;
            case OpenCommand: owner.OpenWindow(); break;
            case ExitCommand: PostQuitMessage(0); break;
            default: owner.Command(choice); break;
        }
    }

    private static unsafe void Send(uint message, string text)
    {
        var data = new NOTIFYICONDATA
        {
            Size = (uint)sizeof(NOTIFYICONDATA), Hwnd = hwnd, Id = IconId, Flags = NIF_MESSAGE | NIF_ICON | NIF_TIP, CallbackMessage = TrayMessage, Icon = icon,
        };
        text.AsSpan(0, Math.Min(text.Length, 127)).CopyTo(new Span<char>(data.Tip, 128));
        ShellNotifyIcon(message, &data);
    }
}
