// Port of pc-telemetry applications.c: the per-application resource list for the panel.

using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;

namespace KVMPanel.Host.Core.Telemetry;

public sealed class ApplicationsSource : IDisposable
{
    internal const int ApplicationLimit = 12, ProcessLimit = 4096, GpuReadingLimit = 16384, GpuEngineLimit = 256;
    private const uint PdhSizeLimit = 2 * 1024 * 1024;
    private const long SamplePeriodMs = 1000, SampleExpiryMs = 5000;
    internal const int AppCpu = 0, AppMemory = 1, AppIo = 2, AppGpu = 3, AppFields = 4;

    internal struct ProcessCounters
    {
        public uint Pid;
        public ulong Birth, Cpu, Read, Written;
        public bool HasCpu, HasIo;
    }

    internal sealed class ProcessRow
    {
        public string Path = "";
        public string Name = "";
        public uint Pid;
        public double Cpu = double.NaN, Memory = double.NaN, Io = double.NaN;
    }

    internal sealed record Application(string Name, double[] Readings);

    internal readonly record struct ApplicationList(Application[] Rows, long SampledAt);

    /// <summary>A WDDM engine reading: the engine key is the instance text from "_luid_" up to "_engtype_".</summary>
    internal readonly record struct GpuReading(uint Pid, string Engine, double Usage);

    private readonly Lock sampleLock = new();
    private Thread? worker;
    private AutoResetEvent? refreshEvent;
    private ManualResetEvent? stopEvent;
    private ApplicationList latest = new([], 0);

    /// <summary>Start the resource worker before starting USB publication.</summary>
    public bool Start()
    {
        if (worker != null)
            return true;
        refreshEvent = new AutoResetEvent(false);
        stopEvent = new ManualResetEvent(false);
        worker = new Thread(ResourceWorker) { IsBackground = true, Name = "Applications" };
        worker.Start();
        return true;
    }

    /// <summary>Stop the resource worker after USB publication has stopped.</summary>
    public void Stop()
    {
        if (worker != null)
        {
            stopEvent!.Set();
            worker.Join();
            worker = null;
        }
        refreshEvent?.Dispose();
        refreshEvent = null;
        stopEvent?.Dispose();
        stopEvent = null;
    }

    public void Dispose() => Stop();

    /// <summary>Return the latest resource array and request a background sample.</summary>
    public JsonNode? Snapshot()
    {
        refreshEvent?.Set();
        ApplicationList list;
        lock (sampleLock)
            list = latest;
        var array = new JsonArray();
        if (list.SampledAt == 0 || Environment.TickCount64 - list.SampledAt > SampleExpiryMs)
            return array;
        foreach (var row in list.Rows)
            array.Add((JsonNode)ToJson(row));
        return array;
    }

    internal static JsonObject ToJson(Application app)
    {
        ReadOnlySpan<string> keys = ["cpu_pct", "memory_bytes", "disk_bps", "gpu_pct"];
        var item = new JsonObject { ["name"] = app.Name };
        for (int i = 0; i < AppFields; ++i)
        {
            double scale = i == AppCpu || i == AppGpu ? 10 : 1;
            double value = app.Readings[i];
            item[keys[i]] = double.IsFinite(value)
                ? JsonValue.Create(Math.Round(value * scale, MidpointRounding.AwayFromZero) / scale)
                : null;
        }
        return item;
    }

    private void ResourceWorker()
    {
        using var sampler = new Sampler();
        WaitHandle[] events = [stopEvent!, refreshEvent!];
        while (WaitHandle.WaitAny(events) == 1)
        {
            long now = Environment.TickCount64;
            if (sampler.SampleAt == 0 || now - sampler.SampleAt >= SamplePeriodMs)
            {
                var current = sampler.Sample(now);
                if (current is { } list)
                {
                    lock (sampleLock)
                        latest = list;
                }
            }
        }
    }

    /// <summary>Extract the PID and engine identity from a WDDM counter instance.</summary>
    internal static GpuReading? ParseEngine(string? name, bool valid, double usage)
    {
        if (name == null || !name.StartsWith("pid_", StringComparison.Ordinal) || !valid ||
            !double.IsFinite(usage) || usage < 0)
            return null;
        int end = 4;
        ulong pid = 0;
        while (end < name.Length && char.IsAsciiDigit(name[end]) && pid <= uint.MaxValue)
            pid = pid * 10 + (ulong)(name[end++] - '0');
        if (pid == 0 || pid > uint.MaxValue || string.CompareOrdinal(name, end, "_luid_", 0, 6) != 0)
            return null;
        int type = name.IndexOf("_engtype_", end, StringComparison.Ordinal);
        if (type < 0)
            return null;
        return new GpuReading((uint)pid, name[end..type], usage);
    }

    /// <summary>Return the busiest engine after combining application members on the same engine.</summary>
    internal static double GroupGpu(IReadOnlyList<GpuReading> readings, IEnumerable<ProcessRow> processes)
    {
        var engines = new List<(string Engine, double Usage)>();
        double maximum = double.NaN;
        foreach (var process in processes)
        {
            int start = 0, end = readings.Count;
            while (start < end)
            {
                int at = start + (end - start) / 2;
                if (readings[at].Pid < process.Pid)
                    start = at + 1;
                else
                    end = at;
            }
            for (int i = start; i < readings.Count && readings[i].Pid == process.Pid; ++i)
            {
                var next = readings[i];
                int engine = engines.FindIndex(e => e.Engine == next.Engine);
                if (engine < 0)
                {
                    if (engines.Count == GpuEngineLimit)
                        return double.NaN;
                    engines.Add((next.Engine, 0));
                    engine = engines.Count - 1;
                }
                engines[engine] = (next.Engine, engines[engine].Usage + next.Usage);
                maximum = double.IsNaN(maximum) ? engines[engine].Usage : Math.Max(maximum, engines[engine].Usage);
            }
        }
        return double.IsFinite(maximum) ? Math.Min(maximum, 100) : double.NaN;
    }

    /// <summary>The executable name without ".exe", cut to 32 UTF-16 units without splitting a pair.</summary>
    internal static string SetName(string executable)
    {
        int length = executable.Length;
        if (length > 4 && Native.CompareStringOrdinal(executable[(length - 4)..], -1, ".exe", -1, true) == 2)
            length -= 4;
        if (length > 32)
            length = 32;
        if (length > 0 && char.IsHighSurrogate(executable[length - 1]))
            --length;
        return executable[..length];
    }

    private static readonly UTF8Encoding StrictUtf8 = new(false, true);

    /// <summary>Convert to UTF-8 and truncate to 48 bytes at a code point boundary; "(process)" if not convertible.</summary>
    internal static string Utf8Name(string wide)
    {
        byte[] converted;
        try
        {
            converted = StrictUtf8.GetBytes(wide);
        }
        catch (EncoderFallbackException)
        {
            return "(process)";
        }
        if (converted.Length > 132)
            return "(process)";
        int length = converted.Length;
        if (length > 48)
        {
            length = 48;
            while ((converted[length] & 0xc0) == 0x80)
                --length;
        }
        return Encoding.UTF8.GetString(converted, 0, length);
    }

    /// <summary>Paths identify groups. Without a path, keep the PID separate.</summary>
    internal static int CompareApps(ProcessRow first, ProcessRow second)
    {
        int order = Native.CompareStringOrdinal(first.Path, -1, second.Path, -1, true);
        return order == 2 && first.Path.Length == 0 ? first.Pid.CompareTo(second.Pid) :
               order != 0 ? order - 2 : first.Pid.CompareTo(second.Pid);
    }

    private static double SumKnown(double first, double second) =>
        !double.IsFinite(first) ? second : double.IsFinite(second) ? first + second : first;

    /// <summary>Merge processes that share an executable path into one application row.</summary>
    internal static List<Application> GroupProcesses(List<ProcessRow> processes, IReadOnlyList<GpuReading> gpu)
    {
        processes.Sort(CompareApps);
        var groups = new List<Application>();
        for (int start = 0; start < processes.Count;)
        {
            var first = processes[start];
            double cpu = first.Cpu, memory = first.Memory, io = first.Io;
            int end = start + 1;
            for (; end < processes.Count && CompareApps(first, processes[end]) == 0; ++end)
            {
                var row = processes[end];
                cpu = SumKnown(cpu, row.Cpu);
                memory = SumKnown(memory, row.Memory);
                io = SumKnown(io, row.Io);
            }
            double gpuUsage = GroupGpu(gpu, processes.GetRange(start, end - start));
            if (double.IsFinite(cpu) || double.IsFinite(memory) || double.IsFinite(io) || double.IsFinite(gpuUsage))
                groups.Add(new Application(Utf8Name(first.Name),
                                           [double.IsFinite(cpu) ? Math.Min(cpu, 100) : double.NaN, memory, io, gpuUsage]));
            start = end;
        }
        return groups;
    }

    /// <summary>Keep leading applications from each sort while bounding the USB payload.</summary>
    internal static Application[] SelectRows(IReadOnlyList<Application> groups)
    {
        var rows = new List<Application>();
        var used = new bool[groups.Count];
        while (rows.Count < ApplicationLimit)
        {
            int before = rows.Count;
            for (int metric = 0; metric < AppFields && rows.Count < ApplicationLimit; ++metric)
            {
                int best = groups.Count;
                double value = -1;
                for (int i = 0; i < groups.Count; ++i)
                {
                    double reading = groups[i].Readings[metric];
                    if (!used[i] && double.IsFinite(reading) && reading > value)
                    {
                        best = i;
                        value = reading;
                    }
                }
                if (best < groups.Count)
                {
                    rows.Add(groups[best]);
                    used[best] = true;
                }
            }
            if (rows.Count == before)
                break;
        }
        return [.. rows];
    }

    private sealed unsafe class Sampler : IDisposable
    {
        private Dictionary<uint, ProcessCounters> previous = [];
        public long SampleAt;
        private nint query, counter;
        private readonly Pdh.ArrayBuffer buffer = new(PdhSizeLimit);
        private readonly List<GpuReading> gpu = [];

        public Sampler()
        {
            if (Pdh.OpenQuery(null, 0, out query) == 0)
                Pdh.AddEnglishCounter(query, @"\GPU Engine(*)\Utilization Percentage", 0, out counter);
            else
                query = 0;
        }

        private void GpuSample()
        {
            gpu.Clear();
            if (counter == 0 || Pdh.CollectQueryData(query) != 0)
                return;
            if (!buffer.Read(counter, out var items, requireBytes: true) || items.Length > GpuReadingLimit)
                return;
            foreach (ref readonly var item in items)
            {
                var name = item.Name == null ? null : new string(item.Name);
                if (ParseEngine(name, Pdh.Valid(item.FmtValue), item.FmtValue.DoubleValue) is { } reading)
                    gpu.Add(reading);
            }
            gpu.Sort((a, b) => a.Pid.CompareTo(b.Pid));
        }

        private ProcessRow SampleProcess(uint pid, string executable, double elapsed, uint cpus,
                                         out ProcessCounters sample)
        {
            var row = new ProcessRow { Pid = pid, Name = SetName(executable) };
            sample = new ProcessCounters { Pid = pid };
            var process = Processes.OpenProcess(Processes.QueryLimitedInformation, false, pid);
            if (process == 0)
                return row;

            char* path = stackalloc char[260];
            uint pathLength = 260;
            if (Processes.QueryFullProcessImageName(process, 0, path, ref pathLength))
                row.Path = new string(path, 0, (int)pathLength);
            var memory = new Processes.MemoryCounters { Cb = (uint)sizeof(Processes.MemoryCounters), PrivateResident = nuint.MaxValue };
            if (Processes.K32GetProcessMemoryInfo(process, &memory, (uint)sizeof(Processes.MemoryCounters)) &&
                memory.PrivateResident != nuint.MaxValue)
                row.Memory = memory.PrivateResident;

            sample.HasCpu = Processes.GetProcessTimes(process, out var birth, out _, out var kernel, out var user);
            if (sample.HasCpu)
            {
                sample.Birth = (ulong)birth;
                sample.Cpu = (ulong)kernel + (ulong)user;
            }
            Processes.IoCounters io;
            sample.HasIo = Processes.GetProcessIoCounters(process, &io);
            if (sample.HasIo)
            {
                sample.Read = io.ReadTransferCount;
                sample.Written = io.WriteTransferCount;
            }
            Native.CloseHandle(process);
            if (!sample.HasCpu || elapsed <= 0)
                return row;

            if (!previous.TryGetValue(pid, out var old) || !old.HasCpu || old.Birth != sample.Birth)
                return row;
            if (cpus != 0 && sample.Cpu >= old.Cpu)
                row.Cpu = (sample.Cpu - old.Cpu) / (100000.0 * elapsed * cpus);

            // Process I/O counts read/write bytes to all targets, including cached or non-disk I/O.
            if (sample.HasIo && old.HasIo && sample.Read >= old.Read && sample.Written >= old.Written)
                row.Io = ((double)(sample.Read - old.Read) + (double)(sample.Written - old.Written)) / elapsed;
            return row;
        }

        public ApplicationList? Sample(long now)
        {
            var snapshot = Processes.CreateToolhelp32Snapshot(2, 0);
            if (snapshot == Native.InvalidHandle)
                return null;
            var entry = new Processes.ProcessEntry { Size = (uint)sizeof(Processes.ProcessEntry) };
            if (!Processes.Process32First(snapshot, &entry))
            {
                Native.CloseHandle(snapshot);
                return null;
            }

            GpuSample();
            long interval = now - SampleAt;
            double elapsed = SampleAt != 0 && interval <= SampleExpiryMs ? interval / 1000.0 : 0;
            uint cpus = Processes.GetActiveProcessorCount(0xffff);
            var rows = new List<ProcessRow>();
            var current = new Dictionary<uint, ProcessCounters>();
            do
            {
                if (entry.ProcessId != 0 && entry.ExeFile[0] != 0)
                {
                    var row = SampleProcess(entry.ProcessId, new string(entry.ExeFile), elapsed, cpus, out var counters);
                    rows.Add(row);
                    current[counters.Pid] = counters;
                }
            } while (rows.Count < ProcessLimit && Processes.Process32Next(snapshot, &entry));
            Native.CloseHandle(snapshot);

            previous = current;
            SampleAt = now;
            return new ApplicationList(SelectRows(GroupProcesses(rows, gpu)), now);
        }

        public void Dispose()
        {
            if (query != 0)
                Pdh.CloseQuery(query);
            query = 0;
            buffer.Dispose();
        }
    }
}

internal static unsafe partial class Processes
{
    public const uint QueryLimitedInformation = 0x1000;

    [StructLayout(LayoutKind.Sequential)]
    public struct ProcessEntry
    {
        public uint Size, Usage, ProcessId;
        public nuint DefaultHeapId;
        public uint ModuleId, Threads, ParentProcessId;
        public int PriClassBase;
        public uint Flags;
        public fixed char ExeFile[260];
    }

    /// <summary>PROCESS_MEMORY_COUNTERS_EX2: the documented EX layout plus PrivateWorkingSetSize and SharedCommitUsage.</summary>
    [StructLayout(LayoutKind.Sequential)]
    public struct MemoryCounters
    {
        public uint Cb, PageFaultCount;
        public nuint PeakWorkingSetSize, WorkingSetSize, QuotaPeakPagedPoolUsage, QuotaPagedPoolUsage,
                     QuotaPeakNonPagedPoolUsage, QuotaNonPagedPoolUsage, PagefileUsage, PeakPagefileUsage, PrivateUsage;
        public nuint PrivateResident;
        public ulong SharedCommit;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct IoCounters
    {
        public ulong ReadOperationCount, WriteOperationCount, OtherOperationCount;
        public ulong ReadTransferCount, WriteTransferCount, OtherTransferCount;
    }

    [LibraryImport("kernel32.dll")]
    public static partial nint CreateToolhelp32Snapshot(uint flags, uint processId);

    [LibraryImport("kernel32.dll", EntryPoint = "Process32FirstW")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static partial bool Process32First(nint snapshot, ProcessEntry* entry);

    [LibraryImport("kernel32.dll", EntryPoint = "Process32NextW")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static partial bool Process32Next(nint snapshot, ProcessEntry* entry);

    [LibraryImport("kernel32.dll")]
    public static partial nint OpenProcess(uint access, [MarshalAs(UnmanagedType.Bool)] bool inherit, uint processId);

    [LibraryImport("kernel32.dll", EntryPoint = "QueryFullProcessImageNameW")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static partial bool QueryFullProcessImageName(nint process, uint flags, char* name, ref uint size);

    [LibraryImport("kernel32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static partial bool K32GetProcessMemoryInfo(nint process, MemoryCounters* counters, uint size);

    [LibraryImport("kernel32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static partial bool GetProcessTimes(nint process, out long creation, out long exit, out long kernel, out long user);

    [LibraryImport("kernel32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static partial bool GetProcessIoCounters(nint process, IoCounters* counters);

    [LibraryImport("kernel32.dll")]
    public static partial uint GetActiveProcessorCount(ushort group);
}
