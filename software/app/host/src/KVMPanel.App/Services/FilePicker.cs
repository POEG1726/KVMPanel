using System.Runtime.InteropServices;

namespace KVMPanel.App.Services;

/// <summary>
/// The Win32 open-file dialog the old windows used (GetOpenFileNameW), so the named filter groups stay the same.
/// </summary>
internal static partial class FilePicker
{
    private const uint FileMustExist = 0x1000, PathMustExist = 0x800, NoChangeDir = 0x8;
    private const int PathChars = 32768;

    [StructLayout(LayoutKind.Sequential)]
    private struct OpenFileName
    {
        public uint StructSize;
        public nint Owner, Instance, Filter, CustomFilter;
        public uint MaxCustomFilter, FilterIndex;
        public nint File;
        public uint MaxFile;
        public nint FileTitle;
        public uint MaxFileTitle;
        public nint InitialDir, Title;
        public uint Flags;
        public ushort FileOffset, FileExtension;
        public nint DefaultExtension, CustomData, Hook, TemplateName, Reserved;
        public uint Reserved2, FlagsEx;
    }

    [LibraryImport("comdlg32.dll", EntryPoint = "GetOpenFileNameW")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool GetOpenFileName(ref OpenFileName name);

    [LibraryImport("comdlg32.dll")]
    private static partial uint CommDlgExtendedError();

    /// <summary>
    /// Shows the dialog. <paramref name="filter"/> is pairs of label and pattern. Returns the path, null when cancelled;
    /// <paramref name="failed"/> is true when Windows could not show the dialog.
    /// </summary>
    public static string? Open(nint owner, (string Label, string Pattern)[] filter, string? title, string initial, out bool failed)
    {
        var filterText = string.Concat(filter.Select(f => f.Label + "\0" + f.Pattern + "\0")) + "\0";
        var buffer = Marshal.AllocHGlobal(PathChars * 2);
        var filterPtr = Marshal.StringToHGlobalUni(filterText);
        var titlePtr = title is null ? 0 : Marshal.StringToHGlobalUni(title);
        try
        {
            var start = (initial.Length < PathChars ? initial : "") + "\0";
            Marshal.Copy(start.ToCharArray(), 0, buffer, start.Length);
            var name = new OpenFileName
            {
                StructSize = (uint)Marshal.SizeOf<OpenFileName>(), Owner = owner, Filter = filterPtr, FilterIndex = 1,
                File = buffer, MaxFile = PathChars, Title = titlePtr, Flags = FileMustExist | PathMustExist | NoChangeDir,
            };
            if (GetOpenFileName(ref name))
            {
                failed = false;
                return Marshal.PtrToStringUni(buffer);
            }
            failed = CommDlgExtendedError() != 0;
            return null;
        }
        finally
        {
            Marshal.FreeHGlobal(buffer);
            Marshal.FreeHGlobal(filterPtr);
            if (titlePtr != 0) Marshal.FreeHGlobal(titlePtr);
        }
    }
}
