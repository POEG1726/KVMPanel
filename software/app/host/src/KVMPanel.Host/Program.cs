namespace KVMPanel.Host;

internal static class Program
{
    [STAThread]
    private static int Main(string[] args)
    {
        // Filled in by the host shell task: single instance, tray, pipe server, sampling and USB threads.
        _ = args;
        return 0;
    }
}
