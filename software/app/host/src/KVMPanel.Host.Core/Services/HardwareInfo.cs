// Short names of the PC's parts for the Dashboard's hardware line, e.g. "Ryzen 9 9950X3D", "RTX 5090",
// "DDR5-6000 2×32G", the board and the internal disks. Read once from the registry, SMBIOS and the disk
// drivers: no WMI, no extra packages, no administrator rights.

using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using Microsoft.Win32;
using Microsoft.Win32.SafeHandles;

namespace KVMPanel.Host.Core.Services;

public sealed partial class HardwareInfo
{
    internal const int NameMax = 64, DiskNameMax = 32, DiskMax = 8;
    private const string DisplayClass = @"SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}";

    private readonly Lazy<JsonObject> _snapshot = new(Read, LazyThreadSafetyMode.ExecutionAndPublication);

    /// <summary>The companion "hardware" object; parts that could not be read are null.</summary>
    public JsonObject Snapshot() => (JsonObject)_snapshot.Value.DeepClone();

    internal static JsonObject Build(string? cpu, string? gpu, string? memory, string? board, IEnumerable<string> disks)
    {
        var list = new JsonArray();
        foreach (var disk in disks.Take(DiskMax))
            list.Add((JsonNode)disk);
        return new JsonObject
        {
            ["cpu"] = Clip(cpu, NameMax),
            ["gpu"] = Clip(gpu, NameMax),
            ["memory"] = Clip(memory, NameMax),
            ["board"] = Clip(board, NameMax),
            ["disks"] = list,
        };
    }

    private static JsonObject Read()
    {
        static T? Try<T>(Func<T?> read) where T : class
        {
            try
            {
                return read();
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException or System.Security.SecurityException
                                           or InvalidCastException or ArgumentException or ExternalException)
            {
                return null;
            }
        }
        return Build(Try(ReadCpu), Try(ReadGpu), Try(ReadMemory), Try(ReadBoard), Try(ReadDisks) ?? []);
    }

    private static string? Clip(string? text, int max)
    {
        text = text?.Trim();
        if (string.IsNullOrEmpty(text))
            return null;
        return text.Length <= max ? text : text[..max].TrimEnd();
    }

    // ---- CPU ----

    private static string? ReadCpu()
    {
        using var key = Registry.LocalMachine.OpenSubKey(@"HARDWARE\DESCRIPTION\System\CentralProcessor\0");
        return CpuName(key?.GetValue("ProcessorNameString") as string);
    }

    /// <summary>"AMD Ryzen 9 9950X3D 16-Core Processor" is "Ryzen 9 9950X3D"; "Intel(R) Core(TM) i9-14900K" is "Core i9-14900K".</summary>
    internal static string? CpuName(string? raw)
    {
        if (string.IsNullOrWhiteSpace(raw))
            return null;
        var name = TradeMarks().Replace(raw, "");
        name = CpuTail().Replace(name, "");
        name = Regex.Replace(name, @"^\s*(\d+th\s+Gen\s+)?(AMD|Intel)\s+", "", RegexOptions.IgnoreCase);
        return Spaces().Replace(name, " ").Trim();
    }

    // ---- GPU ----

    private static string? ReadGpu()
    {
        using var root = Registry.LocalMachine.OpenSubKey(DisplayClass);
        if (root is null)
            return null;
        string? best = null;
        ulong bestMemory = 0;
        foreach (var child in root.GetSubKeyNames())
        {
            if (child.Length != 4 || !child.All(char.IsAsciiDigit))
                continue;
            using var adapter = root.OpenSubKey(child);
            if (adapter?.GetValue("DriverDesc") is not string description ||
                description.Contains("Microsoft", StringComparison.OrdinalIgnoreCase))
                continue;
            ulong memory = adapter.GetValue("HardwareInformation.qwMemorySize") switch
            {
                long q => (ulong)q,
                byte[] { Length: 8 } b => BitConverter.ToUInt64(b),
                int d => (uint)d,
                byte[] { Length: 4 } b => BitConverter.ToUInt32(b),
                _ => 0,
            };
            if (best is null || memory > bestMemory)
            {
                best = description;
                bestMemory = memory;
            }
        }
        return GpuName(best);
    }

    /// <summary>"NVIDIA GeForce RTX 5090" is "RTX 5090"; "AMD Radeon RX 9070 XT" is "RX 9070 XT".</summary>
    internal static string? GpuName(string? raw)
    {
        if (string.IsNullOrWhiteSpace(raw))
            return null;
        var name = TradeMarks().Replace(raw, "");
        name = Regex.Replace(name, @"^\s*(NVIDIA\s+(GeForce\s+)?|AMD\s+(Radeon\s+(?=RX\b))?|Intel\s+)", "",
                             RegexOptions.IgnoreCase);
        name = Regex.Replace(name, @"\s+Graphics\s*$", "", RegexOptions.IgnoreCase);
        return Spaces().Replace(name, " ").Trim();
    }

    // ---- board ----

    private static string? ReadBoard()
    {
        using var key = Registry.LocalMachine.OpenSubKey(@"HARDWARE\DESCRIPTION\System\BIOS");
        return BoardName(key?.GetValue("BaseBoardProduct") as string);
    }

    /// <summary>The board's product name without an OEM code in parentheses, e.g. "MAG X870 TOMAHAWK WIFI (MS-7E51)".</summary>
    internal static string? BoardName(string? raw)
    {
        if (string.IsNullOrWhiteSpace(raw) || raw.Contains("To be filled", StringComparison.OrdinalIgnoreCase))
            return null;
        return Spaces().Replace(Regex.Replace(raw, @"\s*\([^)]*\)\s*$", ""), " ").Trim();
    }

    // ---- memory (SMBIOS type 17) ----

    [LibraryImport("kernel32.dll", SetLastError = true)]
    private static partial uint GetSystemFirmwareTable(uint provider, uint id, [Out] byte[]? buffer, uint size);

    private static string? ReadMemory()
    {
        const uint Rsmb = 0x52534D42; // 'RSMB'
        uint size = GetSystemFirmwareTable(Rsmb, 0, null, 0);
        if (size is 0 or > 1 << 20)
            return null;
        var buffer = new byte[size];
        if (GetSystemFirmwareTable(Rsmb, 0, buffer, size) != size || size < 8)
            return null;
        // RawSMBIOSData: 4 header bytes, a 32-bit table length, then the structures.
        int length = (int)Math.Min(BitConverter.ToUInt32(buffer, 4), size - 8);
        return MemoryName(MemoryModules(buffer.AsSpan(8, length)));
    }

    /// <summary>One installed module: size in MiB, SMBIOS memory type and configured speed in MT/s.</summary>
    internal readonly record struct Module(long SizeMiB, byte Type, int Speed);

    internal static List<Module> MemoryModules(ReadOnlySpan<byte> table)
    {
        var modules = new List<Module>();
        int at = 0;
        while (at + 4 <= table.Length)
        {
            byte type = table[at], length = table[at + 1];
            if (length < 4 || at + length > table.Length)
                break;
            if (type == 127)
                break;
            if (type == 17 && length >= 0x17)
            {
                var s = table.Slice(at, length);
                int size = BitConverter.ToUInt16(s[0x0C..]);
                long mib = size switch
                {
                    0 or 0xFFFF => 0,
                    0x7FFF when length >= 0x20 => BitConverter.ToUInt32(s[0x1C..]) & 0x7FFFFFFF,
                    _ => (size & 0x8000) != 0 ? (size & 0x7FFF) / 1024 : size,
                };
                int speed = length >= 0x22 ? BitConverter.ToUInt16(s[0x20..]) : 0;
                if (speed is 0 or 0xFFFF)
                    speed = BitConverter.ToUInt16(s[0x15..]);
                if (speed == 0xFFFF)
                    speed = 0;
                if (mib > 0)
                    modules.Add(new Module(mib, s[0x12], speed));
            }
            // Skip the formatted part, then the string set, which ends with two zero bytes.
            int next = at + length;
            while (next + 1 < table.Length && (table[next] != 0 || table[next + 1] != 0))
                ++next;
            at = next + 2;
        }
        return modules;
    }

    /// <summary>"DDR5-6000 2×32G"; mixed sizes give the total, e.g. "DDR5-6000 48G".</summary>
    internal static string? MemoryName(IReadOnlyList<Module> modules)
    {
        if (modules.Count == 0)
            return null;
        string? kind = modules[0].Type switch
        {
            0x18 => "DDR3",
            0x1A => "DDR4",
            0x1B => "LPDDR",
            0x1C => "LPDDR2",
            0x1D => "LPDDR3",
            0x1E => "LPDDR4",
            0x22 => "DDR5",
            0x23 => "LPDDR5",
            _ => null,
        };
        int speed = modules.Min(m => m.Speed);
        var name = new StringBuilder(kind ?? "RAM");
        if (speed > 0)
            name.Append('-').Append(speed);
        name.Append(' ');
        static string Gib(long mib) => mib % 1024 == 0 ? $"{mib / 1024}G" : $"{mib / 1024.0:0.#}G";
        if (modules.All(m => m.SizeMiB == modules[0].SizeMiB))
            name.Append(modules.Count == 1 ? "" : $"{modules.Count}×").Append(Gib(modules[0].SizeMiB));
        else
            name.Append(Gib(modules.Sum(m => m.SizeMiB)));
        return name.ToString();
    }

    // ---- disks ----

    [LibraryImport("kernel32.dll", EntryPoint = "CreateFileW", SetLastError = true, StringMarshalling = StringMarshalling.Utf16)]
    private static partial SafeFileHandle CreateFile(string name, uint access, uint share, nint security, uint disposition,
                                                     uint flags, nint template);

    [LibraryImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool DeviceIoControl(SafeFileHandle device, uint code, byte[] input, int inputSize,
                                                byte[] output, int outputSize, out int returned, nint overlapped);

    private static List<string> ReadDisks()
    {
        const uint ShareReadWrite = 3, OpenExisting = 3;
        const uint StorageQueryProperty = 0x002D1400, DriveGeometryEx = 0x000700A0;
        var disks = new List<string>();
        for (int n = 0, missing = 0; n < 32 && missing < 4; ++n)
        {
            // Zero access rights: enough for both queries below, and needs no administrator rights.
            using var device = CreateFile($@"\\.\PhysicalDrive{n}", 0, ShareReadWrite, 0, OpenExisting, 0, 0);
            if (device.IsInvalid)
            {
                ++missing;
                continue;
            }
            missing = 0;
            var query = new byte[12]; // StorageDeviceProperty, PropertyStandardQuery
            var descriptor = new byte[1024];
            if (!DeviceIoControl(device, StorageQueryProperty, query, query.Length, descriptor, descriptor.Length,
                                 out int got, 0) || got < 40)
                continue;
            var geometry = new byte[256];
            if (!DeviceIoControl(device, DriveGeometryEx, [], 0, geometry, geometry.Length, out int geometryGot, 0) ||
                geometryGot < 32)
                continue;
            byte removable = descriptor[10];
            int bus = BitConverter.ToInt32(descriptor, 28);
            string? product = DescriptorString(descriptor, got, BitConverter.ToInt32(descriptor, 16));
            string? vendor = DescriptorString(descriptor, got, BitConverter.ToInt32(descriptor, 12));
            long bytes = BitConverter.ToInt64(geometry, 24);
            if (removable != 0 || !InternalBus(bus))
                continue;
            if (DiskName(vendor, product, bytes) is { } name)
                disks.Add(name);
        }
        return disks;
    }

    private static string? DescriptorString(byte[] descriptor, int length, int offset)
    {
        if (offset <= 0 || offset >= length)
            return null;
        int end = Array.IndexOf(descriptor, (byte)0, offset, length - offset);
        return Encoding.ASCII.GetString(descriptor, offset, (end < 0 ? length : end) - offset).Trim();
    }

    /// <summary>SATA, SAS, SCSI, ATA, RAID and NVMe; not USB, SD, virtual or Storage Spaces disks.</summary>
    internal static bool InternalBus(int bus) => bus is 1 or 3 or 8 or 10 or 11 or 17;

    private static readonly string[] DiskVendors =
    [
        "Samsung", "Western Digital", "WDC", "WD", "Crucial", "Kingston", "SK hynix", "SKHynix", "KIOXIA", "Toshiba",
        "Seagate", "Lexar", "ADATA", "XPG", "Corsair", "Sabrent", "Solidigm", "Intel", "Micron", "Hikvision", "HIKSEMI",
        "Netac", "Fanxiang", "ZHITAI", "Lenovo", "Patriot", "TEAM", "TeamGroup", "PNY", "SanDisk", "Gigabyte", "Aorus",
        "MSI", "Acer", "Predator", "HP", "Phison", "Hynix", "Silicon Power", "Transcend",
    ];

    /// <summary>"Samsung SSD 990 EVO Plus 4TB" with 4 TB is "990 EVO Plus 4T"; a bare model is "SSD 2T".</summary>
    internal static string? DiskName(string? vendor, string? product, long bytes)
    {
        if (bytes <= 0)
            return null;
        var model = $"{vendor} {product}";
        model = TradeMarks().Replace(model, "");
        foreach (var name in DiskVendors)
            model = Regex.Replace(model, $@"(?<![\w-]){Regex.Escape(name)}(?![\w-])", "", RegexOptions.IgnoreCase);
        model = Regex.Replace(model, @"\b\d+(\.\d+)?\s*[GT]B?\b", "", RegexOptions.IgnoreCase);
        model = Regex.Replace(model, @"\b(with\s+heatsink|NVMe|M\.2|PCIe(\s*\d(\.\d)?)?)\b", "", RegexOptions.IgnoreCase);
        model = Spaces().Replace(model, " ").Trim(' ', '-', '_');
        var words = model.Split(' ', StringSplitOptions.RemoveEmptyEntries).ToList();
        if (words.Count > 1 && words[0].Equals("SSD", StringComparison.OrdinalIgnoreCase))
            words.RemoveAt(0);
        // A part number alone ("MZVL21T0HCLR-00B00") says nothing to a reader.
        if (words.Count == 1 && words[0].Length > 10 && words[0].Any(char.IsAsciiDigit) && words[0].Any(char.IsAsciiLetter))
            words.Clear();
        model = words.Count == 0 ? "SSD" : string.Join(' ', words);
        var size = SizeName(bytes);
        int room = DiskNameMax - size.Length - 1;
        if (model.Length > room)
            model = model[..room].TrimEnd();
        return $"{model} {size}";
    }

    /// <summary>Marketing sizes: 4 TB is "4T", 2 TB "2T", 512 GB "512G", 1.92 TB "1.9T".</summary>
    internal static string SizeName(long bytes)
    {
        double tb = bytes / 1e12;
        if (tb >= 0.95)
        {
            double rounded = Math.Round(tb);
            return Math.Abs(tb - rounded) < 0.06 ? $"{rounded:0}T" : $"{Math.Floor(tb * 10) / 10:0.#}T";
        }
        return $"{Math.Round(bytes / 1e9):0}G";
    }

    [GeneratedRegex(@"\((R|TM|C)\)|®|™", RegexOptions.IgnoreCase)]
    private static partial Regex TradeMarks();

    [GeneratedRegex(@"\s+(\d+-Core\s+Processor|Processor|CPU\s*@.*|with\s+Radeon.*|w/\s*Radeon.*)\s*$", RegexOptions.IgnoreCase)]
    private static partial Regex CpuTail();

    [GeneratedRegex(@"\s+")]
    private static partial Regex Spaces();
}
