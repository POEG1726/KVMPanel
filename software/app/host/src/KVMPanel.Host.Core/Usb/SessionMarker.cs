// Port of the session marker helpers in pc-telemetry main.c: the active user's instance owns the USB link.

using static KVMPanel.Host.Core.Usb.UsbNative;

namespace KVMPanel.Host.Core.Usb;

public static class SessionMarker
{
    public static string Name(uint session) => $"Global\\KVMPanelTelemetrySession.{session}";

    /// <summary>Create this session's marker at startup; keep it open for the process lifetime. Null on failure.</summary>
    public static IDisposable? Create()
    {
        if (!ProcessIdToSessionId((uint)Environment.ProcessId, out var session))
            return null;
        var handle = CreateEvent(0, false, false, Name(session));
        return handle != 0 ? new Marker(handle) : null;
    }

    /// <summary>Prefer the active user's instance, while a sole background instance can still report disabled.</summary>
    public static bool ActiveInstanceExists()
    {
        uint session = WTSGetActiveConsoleSessionId();
        if (session == uint.MaxValue || HostDesktop.LocalSession())
            return false;
        var instance = OpenEvent(0x00100000, false, Name(session)); // SYNCHRONIZE
        if (instance == 0)
            return LastError == ERROR_ACCESS_DENIED;
        CloseHandle(instance);
        return true;
    }

    private sealed class Marker(nint handle) : IDisposable
    {
        private nint handle = handle;

        public void Dispose()
        {
            if (handle != 0)
                CloseHandle(handle);
            handle = 0;
        }
    }
}
