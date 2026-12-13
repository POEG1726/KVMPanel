using KVMPanel.Host.Contracts;
using KVMPanel.Host.Core.Settings;
using Microsoft.Win32;

namespace KVMPanel.Host.Tests.Host;

public sealed class SettingsStoreTests : IDisposable
{
    private readonly string path = @"Software\KVMPanel\Test-" + Guid.NewGuid().ToString("N");

    public void Dispose() => Registry.CurrentUser.DeleteSubKeyTree(path, throwOnMissingSubKey: false);

    [Fact]
    public void MissingKeyGivesDefaults() =>
        Assert.Equal(SettingsStore.Defaults, new SettingsStore(path).Current);

    [Fact]
    public void OutOfRangeValuesFallBackGroupsAreMaskedAndAnOldCaptureMonitorIsIgnored()
    {
        using (var key = Registry.CurrentUser.CreateSubKey(path))
        {
            key.SetValue("IntervalMs", 100, RegistryValueKind.DWord);
            key.SetValue("Groups", 0x1FF, RegistryValueKind.DWord);
            key.SetValue("AllowClipboard", 1, RegistryValueKind.DWord);
            key.SetValue("CaptureMonitor", @"\?\DISPLAY#X", RegistryValueKind.String);
        }
        var loaded = new SettingsStore(path).Current;
        Assert.Equal(1000, loaded.IntervalMs);
        Assert.Equal(0xFFu, loaded.Groups);
        Assert.True(loaded.AllowClipboard);
        Assert.Equal(SettingsStore.Defaults with { Groups = 0xFF, AllowClipboard = true }, loaded);
        // Saving leaves the value of older versions alone.
        new SettingsStore(path).Save(loaded);
        using var stored = Registry.CurrentUser.OpenSubKey(path)!;
        Assert.Equal(@"\?\DISPLAY#X", stored.GetValue("CaptureMonitor"));
    }

    [Fact]
    public void SaveWritesEveryValueAndBumpsTheGeneration()
    {
        var store = new SettingsStore(path);
        HostSettings? seen = null;
        store.Changed += s => seen = s;
        var saved = store.Save(new HostSettings(500, 5, true, "cmd /c \"x.cmd\"", "Model B"));
        Assert.Equal(2u, store.Generation);
        Assert.Equal(saved, seen);
        Assert.Equal(saved, new SettingsStore(path).Current);
    }

    [Fact]
    public void SaveRejectsAnIntervalOutOfRange()
    {
        var store = new SettingsStore(path);
        var error = Assert.Throws<SettingsException>(() => store.Save(SettingsStore.Defaults with { IntervalMs = 60001 }));
        Assert.Equal("Enter a sampling interval of 250–60000 ms.", error.Message);
        Assert.Equal(1u, store.Generation);
    }

    [Theory]
    [InlineData(@"G:\basalt\basalt-ctl.ps1", @"pwsh -NoProfile -ExecutionPolicy Bypass -File ""G:\basalt\basalt-ctl.ps1"" start")]
    [InlineData(@"G:\x\run.PS1", @"pwsh -NoProfile -ExecutionPolicy Bypass -File ""G:\x\run.PS1""")]
    [InlineData(@"G:\x\go.bat", @"cmd /c ""G:\x\go.bat""")]
    [InlineData(@"G:\x\basalt.exe", @"""G:\x\basalt.exe""")]
    public void StartCommandForAPickedScript(string path, string command) =>
        Assert.Equal(command, HostRules.StartCommandFor(path));
}
