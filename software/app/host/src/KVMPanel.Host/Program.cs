// Port of pc-telemetry main.c wWinMain: command line, single instance, session marker, then the tray loop.

using System.Text;
using KVMPanel.Host.Core.Services;
using KVMPanel.Host.Core.Telemetry;
using KVMPanel.Host.Core.Usb;
using static KVMPanel.Host.Native;

namespace KVMPanel.Host;

internal static class Program
{
    private const uint AttachParentProcess = uint.MaxValue;

    [STAThread]
    private static int Main(string[] args)
    {
        // The C collector wrote UTF-8 bytes without a BOM, whatever the console code page.
        if (args is ["--claude-statusline"])
        {
            using var input = new StreamReader(Console.OpenStandardInput(), new UTF8Encoding(false));
            using var output = new StreamWriter(Console.OpenStandardOutput(), new UTF8Encoding(false));
            return AiQuota.StatusLine(input, output);
        }
        if (args is ["--once"])
        {
            if (GetStdHandle(-11) is 0 or -1)
                AttachConsole(AttachParentProcess);
            using var output = new StreamWriter(Console.OpenStandardOutput(), new UTF8Encoding(false));
            return Probe.Run(output);
        }
        var hidden = args is ["--tray"];

        // The old collector's name: the old and new programs never both drive the USB link.
        using var single = new Mutex(false, @"Local\KVMPanelTelemetry", out var first);
        if (!first)
        {
            var current = Tray.Find();
            if (current != 0)
                PostMessage(current, Tray.OpenMessage, 0, 0);
            return 0;
        }

        // Tells another session's instance that this session's user is here (active_instance_exists).
        using var marker = SessionMarker.Create();
        using var runtime = new HostRuntime();
        runtime.Start();
        if (!hidden)
            runtime.OpenWindow();
        Tray.Run(runtime);
        return 0;
    }
}
