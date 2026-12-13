using KVMPanel.Host.Core.Telemetry;
using static KVMPanel.Host.Core.Telemetry.ApplicationsSource;

namespace KVMPanel.Host.Tests.Telemetry;

/// <summary>Process merging ("进程合并"), GPU engine grouping, row selection and the snapshot JSON.</summary>
[Collection("Live hardware")]
public class ApplicationsTests
{
    private static ProcessRow Row(uint pid, string path, string name, double cpu = double.NaN,
                                  double memory = double.NaN, double io = double.NaN) =>
        new() { Pid = pid, Path = path, Name = name, Cpu = cpu, Memory = memory, Io = io };

    [Fact]
    public void ParsesWddmEngineInstances()
    {
        var reading = ParseEngine("pid_1234_luid_0x00000000_0x0000D1A4_phys_0_eng_0_engtype_3D", true, 12.5);
        Assert.Equal(new GpuReading(1234, "_luid_0x00000000_0x0000D1A4_phys_0_eng_0", 12.5), reading);
        Assert.Null(ParseEngine("pid_0_luid_0x0_phys_0_eng_0_engtype_3D", true, 1));
        Assert.Null(ParseEngine("pid_12_luid_0x0_phys_0_eng_0", true, 1));
        Assert.Null(ParseEngine("pid_12_x_luid_0x0_engtype_3D", true, 1));
        Assert.Null(ParseEngine("_Total", true, 1));
        Assert.Null(ParseEngine("pid_12_luid_0x0_phys_0_eng_0_engtype_3D", false, 1));
        Assert.Null(ParseEngine("pid_12_luid_0x0_phys_0_eng_0_engtype_3D", true, -1));
        Assert.Null(ParseEngine("pid_12_luid_0x0_phys_0_eng_0_engtype_3D", true, double.NaN));
        Assert.Null(ParseEngine("pid_99999999999_luid_0x0_engtype_3D", true, 1));
    }

    [Fact]
    public void GpuUsageSumsMembersPerEngineAndTakesTheBusiest()
    {
        var readings = new List<GpuReading>
        {
            new(10, "_luid_a_eng_0", 30), new(10, "_luid_a_eng_1", 5),
            new(11, "_luid_a_eng_0", 25), new(11, "_luid_a_eng_1", 50),
            new(12, "_luid_a_eng_0", 90), new(13, "_luid_a_eng_0", 80),
        };
        Assert.Equal(55, GroupGpu(readings, [Row(10, "", "a"), Row(11, "", "a")]));
        Assert.Equal(100, GroupGpu(readings, [Row(12, "", "b"), Row(13, "", "b")])); // capped
        Assert.True(double.IsNaN(GroupGpu(readings, [Row(14, "", "c")])));
    }

    [Fact]
    public void NamesDropExeAndCutAtThirtyTwoUnits()
    {
        Assert.Equal("chrome", SetName("chrome.exe"));
        Assert.Equal("Chrome", SetName("Chrome.EXE"));
        Assert.Equal(".exe", SetName(".exe"));
        Assert.Equal("svchost.dll", SetName("svchost.dll"));
        Assert.Equal(new string('x', 32), SetName(new string('x', 40) + ".exe"));
        Assert.Equal(new string('x', 31), SetName(new string('x', 31) + "\U0001F600.exe")); // no split pair
        Assert.Equal("微信", Utf8Name("微信"));
        Assert.Equal(new string('中', 16), Utf8Name(new string('中', 20))); // 48 UTF-8 bytes
        Assert.Equal(new string('é', 24), Utf8Name(new string('é', 24) + "a"));
        Assert.Equal("a" + new string('é', 23), Utf8Name("a" + new string('é', 24))); // no split code point
        Assert.Equal("(process)", Utf8Name("bad\ud800"));
    }

    [Fact]
    public void MergesProcessesThatShareAnExecutablePath()
    {
        var processes = new List<ProcessRow>
        {
            Row(30, @"C:\Apps\Code.exe", "Code", cpu: 10, memory: 1000, io: 5),
            Row(5, @"C:\Windows\explorer.exe", "explorer", cpu: 1, memory: 500),
            Row(31, @"c:\apps\code.EXE", "Code", cpu: 2.5, memory: double.NaN, io: 7),
            Row(40, "", "System", memory: 100),
            Row(41, "", "System", memory: 200),
            Row(50, @"C:\x\idle.exe", "idle"),
            Row(32, @"C:\Apps\Code.exe", "Code", cpu: 95, memory: 10),
        };
        var gpu = new List<GpuReading> { new(31, "_e0", 40), new(32, "_e0", 30) };
        var groups = GroupProcesses(processes, gpu);
        var summary = groups.Select(g => (g.Name, g.Readings[AppCpu], g.Readings[AppMemory], g.Readings[AppIo], g.Readings[AppGpu])).ToArray();
        // Path-less processes stay separate (by PID); the path compare ignores case; NaN members do not erase known sums.
        Assert.Equal(
        [
            ("System", double.NaN, 100, double.NaN, double.NaN),
            ("System", double.NaN, 200, double.NaN, double.NaN),
            ("Code", 100, 1010, 12, 70),
            ("explorer", 1, 500, double.NaN, double.NaN),
        ], summary);
    }

    [Fact]
    public void SelectsLeadersOfEachSortInTurn()
    {
        Application App(string name, double cpu, double memory, double io, double gpu) => new(name, [cpu, memory, io, gpu]);
        var groups = new List<Application>();
        for (int i = 0; i < 30; ++i)
            groups.Add(App($"p{i}", i, 1000 - i, i == 7 ? 1e6 : double.NaN, i == 3 ? 50 : double.NaN));
        var rows = SelectRows(groups);
        Assert.Equal(["p29", "p0", "p7", "p3", "p28", "p1", "p27", "p2", "p26", "p4", "p25", "p5",
                      "p24", "p6", "p23", "p8", "p22", "p9", "p21", "p10", "p20", "p11", "p19", "p12"],
                     rows.Select(r => r.Name));
        Assert.Empty(SelectRows([App("none", double.NaN, double.NaN, double.NaN, double.NaN)]));
        Assert.Single(SelectRows([App("tie", 0, -2, double.NaN, double.NaN)]));
    }

    [Fact]
    public void SnapshotRowJson()
    {
        var json = ToJson(new Application("Code", [12.34, 1234567.0, double.NaN, 99.95])).ToJsonString();
        Assert.Equal("{\"name\":\"Code\",\"cpu_pct\":12.3,\"memory_bytes\":1234567,\"disk_bps\":null,\"gpu_pct\":100}", json);
        json = ToJson(new Application("a\"b", [0.25, 0.5, 2.5, 0.05])).ToJsonString();
        Assert.Equal("{\"name\":\"a\\u0022b\",\"cpu_pct\":0.3,\"memory_bytes\":1,\"disk_bps\":3,\"gpu_pct\":0.1}", json);
    }

    [Fact]
    public void LiveWorkerReportsThisProcess()
    {
        using var source = new ApplicationsSource();
        Assert.True(source.Start());
        Assert.True(source.Start());
        Assert.Empty(source.Snapshot()!.AsArray()); // first call only requests a sample
        var deadline = Environment.TickCount64 + 5000;
        System.Text.Json.Nodes.JsonArray rows;
        do
        {
            Thread.Sleep(200);
            rows = source.Snapshot()!.AsArray();
        } while (rows.Count == 0 && Environment.TickCount64 < deadline);
        Assert.InRange(rows.Count, 1, ApplicationLimit);
        foreach (var row in rows)
            Assert.Equal(["name", "cpu_pct", "memory_bytes", "disk_bps", "gpu_pct"], row!.AsObject().Select(p => p.Key));
        source.Stop();
        source.Stop();
    }
}
