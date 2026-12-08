// Port of the Win32 providers in pc-telemetry host_agent.c: session state, displays, foreground window, clipboard.

using System.Runtime.InteropServices;
using KVMPanel.Host.Contracts;
using static KVMPanel.Host.Core.Usb.UsbNative;

namespace KVMPanel.Host.Core.Usb;

public static unsafe class HostDesktop
{
    /// <summary>Determine whether this process belongs to the local console, including when locked.</summary>
    public static bool LocalSession() =>
        ProcessIdToSessionId((uint)Environment.ProcessId, out var session) &&
        session != 0 && session == WTSGetActiveConsoleSessionId();

    internal static HostSession CurrentSession()
    {
        if (!LocalSession())
            return HostSession.Locked;
        // WTSSessionInfoEx = 25; WTSINFOEXW is 224 bytes, Level at 0, SessionState at 12, SessionFlags at 16.
        if (!WTSQuerySessionInformation(0, 0xffffffff, 25, out var buffer, out var size))
            return HostSession.Locked;
        var info = (byte*)buffer;
        bool unlocked = size >= 224 && *(uint*)info == 1 && *(int*)(info + 12) == 0 && *(int*)(info + 16) == 1;
        WTSFreeMemory(buffer);
        if (!unlocked)
            return HostSession.Locked;
        int screensaver = 0;
        if (SystemParametersInfo(0x0072, 0, &screensaver, 0) && screensaver != 0)
            return HostSession.Screensaver;

        var desktop = OpenInputDesktop(0, false, 0x0001);
        if (desktop == 0)
            return HostSession.SecureDesktop;
        char* name = stackalloc char[64];
        bool normal = GetUserObjectInformation(desktop, 2, name, 128, null) &&
                      string.Equals(Text(name, 64), "Default", StringComparison.OrdinalIgnoreCase);
        CloseDesktop(desktop);
        return normal && LocalSession() ? HostSession.Unlocked : HostSession.SecureDesktop;
    }

    public static bool ClipboardAllowed() => CurrentSession() == HostSession.Unlocked;

    private sealed class DisplayList
    {
        public List<DisplayInfo> Items { get; } = [];
        public bool Truncated { get; set; }
    }

    /// <summary>Prefer the monitor interface path, which survives changes to the GDI display number.</summary>
    [UnmanagedCallersOnly]
    private static int AddDisplay(nint monitor, nint dc, RECT* area, nint user)
    {
        var displays = (DisplayList)GCHandle.FromIntPtr(user).Target!;
        if (displays.Items.Count == HostAgent.MaxDisplays)
        {
            displays.Truncated = true;
            return 0;
        }
        var info = new MONITORINFOEXW { cbSize = (uint)sizeof(MONITORINFOEXW) };
        if (!GetMonitorInfo(monitor, &info))
            return 1;
        var device = new DISPLAY_DEVICEW { cb = (uint)sizeof(DISPLAY_DEVICEW) };
        EnumDisplayDevices(info.szDevice, 0, &device, 1); // EDD_GET_DEVICE_INTERFACE_NAME
        var gdi = Text(info.szDevice, 32);
        var id = Text(device.DeviceID, 128);
        var name = Text(device.DeviceString, 128);
        int scale = GetScaleFactorForMonitor(monitor, out var factor) >= 0 ? factor : 0;
        displays.Items.Add(new DisplayInfo(id.Length > 0 ? id : gdi, name.Length > 0 ? name : gdi,
            info.rcMonitor.Left, info.rcMonitor.Top, info.rcMonitor.Right, info.rcMonitor.Bottom, scale,
            (info.dwFlags & 1) != 0));
        return 1;
    }

    private static DisplayList ReadDisplays()
    {
        var displays = new DisplayList();
        var handle = GCHandle.Alloc(displays);
        var previous = SetThreadDpiAwarenessContext(-4); // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
        try
        {
            EnumDisplayMonitors(0, 0, &AddDisplay, GCHandle.ToIntPtr(handle));
        }
        finally
        {
            if (previous != 0)
                SetThreadDpiAwarenessContext(previous);
            handle.Free();
        }
        return displays;
    }

    /// <summary>Active monitors with physical coordinates and persistent identifiers.</summary>
    public static IReadOnlyList<DisplayInfo> Displays() => ReadDisplays().Items;

    internal static void ReadDesktop(Desktop snapshot)
    {
        var displays = ReadDisplays();
        snapshot.Displays.AddRange(displays.Items);
        snapshot.DisplaysTruncated = displays.Truncated;
        if (CurrentSession() != HostSession.Unlocked)
            return;
        snapshot.CursorValid = GetPhysicalCursorPos(out var cursor);
        snapshot.CursorX = cursor.X;
        snapshot.CursorY = cursor.Y;
        var window = GetForegroundWindow();
        if (window == 0)
            return;
        snapshot.Foreground = true;
        char* title = stackalloc char[1024];
        int length = GetWindowText(window, title, 1024);
        snapshot.Title = length > 0 ? new string(title, 0, length) : "";
        snapshot.Truncated = length == 1023;
        GetWindowThreadProcessId(window, out var pid);
        var process = OpenProcess(0x1000, false, pid); // PROCESS_QUERY_LIMITED_INFORMATION
        if (process != 0)
        {
            var full = new char[32768];
            uint size = (uint)full.Length;
            fixed (char* path = full)
            {
                if (QueryFullProcessImageName(process, 0, path, ref size))
                {
                    var text = new string(path, 0, (int)size);
                    var name = text[(text.LastIndexOf('\\') + 1)..];
                    if (name.Length > 259)
                    {
                        name = name[..259];
                        snapshot.Truncated = true;
                    }
                    snapshot.Process = name;
                }
            }
            CloseHandle(process);
        }
    }

    /// <summary>Copy a bounded CF_UNICODETEXT snapshot while the clipboard is open.</summary>
    internal static string? ReadClipboard(int capacity, out string text, out bool truncated)
    {
        text = "";
        truncated = false;
        if (!OpenClipboard(0))
            return "clipboard_busy";
        string? error = null;
        if (IsClipboardFormatAvailable(13)) // CF_UNICODETEXT
        {
            var value = GetClipboardData(13);
            var source = value != 0 ? (char*)GlobalLock(value) : null;
            if (source != null)
            {
                long available = (long)GlobalSize(value) / 2;
                long limit = Math.Min(available, capacity);
                int count = 0;
                while (count < limit && source[count] != '\0')
                    ++count;
                if (count == capacity)
                {
                    truncated = true;
                    --count;
                    if (count > 0 && source[count - 1] >= 0xd800 && source[count - 1] <= 0xdbff)
                        --count;
                }
                else if (count == available)
                {
                    error = "clipboard_unavailable";
                }
                text = new string(source, 0, count);
                GlobalUnlock(value);
            }
            else
            {
                error = "clipboard_unavailable";
            }
        }
        CloseClipboard();
        return error;
    }
}

/// <summary>The real providers.</summary>
internal sealed class WindowsAgentSources : IAgentSources
{
    public HostSession Session() => HostDesktop.CurrentSession();
    public void Desktop(Desktop desktop) => HostDesktop.ReadDesktop(desktop);
    public string? Clipboard(int capacity, out string text, out bool truncated) =>
        HostDesktop.ReadClipboard(capacity, out text, out truncated);
    public string? Eject(uint parent, long deadline) => HostEject.Eject(parent, deadline);
}
