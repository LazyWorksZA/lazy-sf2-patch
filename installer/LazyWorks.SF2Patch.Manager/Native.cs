using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;

namespace LazyWorks.SF2Patch.Manager;

/// <summary>
/// The few native Windows dialogs the helper uses, without WinForms: a TaskDialog (comctl32 v6, activated
/// by app.manifest) and the standard folder picker (IFileOpenDialog with FOS_PICKFOLDERS).
/// </summary>
static class Native
{
    public const int ButtonChoose = 1001;
    public const int ButtonClose = 8;  // IDCLOSE

    public enum Icon { Information = -3, Warning = -1, Error = -2 }

    [StructLayout(LayoutKind.Sequential, Pack = 1)]
    struct TaskDialogConfig
    {
        public uint cbSize;
        public IntPtr hwndParent, hInstance;
        public uint dwFlags, dwCommonButtons;
        public IntPtr pszWindowTitle, pszMainIcon, pszMainInstruction, pszContent;
        public uint cButtons;
        public IntPtr pButtons;
        public int nDefaultButton;
        public uint cRadioButtons;
        public IntPtr pRadioButtons;
        public int nDefaultRadioButton;
        public IntPtr pszVerificationText, pszExpandedInformation, pszExpandedControlText, pszCollapsedControlText,
            pszFooterIcon, pszFooter, pfCallback, lpCallbackData;
        public uint cxWidth;
    }

    [StructLayout(LayoutKind.Sequential, Pack = 1)]
    struct TaskDialogButton { public int id; public IntPtr text; }

    [DllImport("comctl32.dll", ExactSpelling = true)]
    static extern int TaskDialogIndirect(ref TaskDialogConfig config, out int button, IntPtr radio, IntPtr verification);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern int MessageBoxW(IntPtr hwnd, string text, string caption, uint type);

    /// <summary>
    /// Shows a TaskDialog with a heading, a text, an optional "choose" command link and a Close button;
    /// returns the button pressed (<see cref="ButtonChoose"/> or <see cref="ButtonClose"/>). Falls back to a
    /// plain message box (always "close") if TaskDialog is unavailable.
    /// </summary>
    public static int Show(string heading, string text, Icon icon, string? chooseText)
    {
        var strings = new List<IntPtr>();
        IntPtr Str(string s) { IntPtr p = Marshal.StringToHGlobalUni(s); strings.Add(p); return p; }
        IntPtr buttons = IntPtr.Zero;
        try
        {
            var cfg = new TaskDialogConfig
            {
                cbSize = (uint)Marshal.SizeOf<TaskDialogConfig>(),
                dwFlags = 0x8 | (chooseText != null ? 0x10u : 0),  // allow cancel (Esc), command links
                dwCommonButtons = 0x20,                              // Close
                pszWindowTitle = Str("Lazy SF2 Patch"),
                pszMainIcon = (IntPtr)(ushort)(short)(int)icon,
                pszMainInstruction = Str(heading),
                pszContent = Str(text),
            };
            if (chooseText != null)
            {
                buttons = Marshal.AllocHGlobal(Marshal.SizeOf<TaskDialogButton>());
                Marshal.StructureToPtr(new TaskDialogButton { id = ButtonChoose, text = Str(chooseText) }, buttons, false);
                cfg.cButtons = 1;
                cfg.pButtons = buttons;
                cfg.nDefaultButton = ButtonChoose;
            }
            return TaskDialogIndirect(ref cfg, out int pressed, IntPtr.Zero, IntPtr.Zero) == 0 ? pressed : ButtonClose;
        }
        catch (Exception e) when (e is EntryPointNotFoundException or DllNotFoundException or BadImageFormatException)
        {
            MessageBoxW(IntPtr.Zero, heading + "\n\n" + text, "Lazy SF2 Patch", icon == Icon.Information ? 0x40u : 0x30u);
            return ButtonClose;
        }
        finally
        {
            foreach (IntPtr p in strings) Marshal.FreeHGlobal(p);
            if (buttons != IntPtr.Zero) Marshal.FreeHGlobal(buttons);
        }
    }

    public static void Message(string text, bool warning) =>
        MessageBoxW(IntPtr.Zero, text, "Lazy SF2 Patch", warning ? 0x30u : 0x40u);

    // FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_DONTADDTORECENT
    const uint FolderOptions = 0x20 | 0x40 | 0x2000000;

    static IFileOpenDialog CreateFolderDialog(string title)
    {
        var dlg = (IFileOpenDialog)new FileOpenDialogCoClass();
        dlg.GetOptions(out uint opts);
        dlg.SetOptions(opts | FolderOptions);
        dlg.SetTitle(title);
        return dlg;
    }

    /// <summary>For tests: builds the folder dialog (no Show) and returns its options, so a wrong interface layout fails.</summary>
    internal static uint ProbeFolderDialog()
    {
        var dlg = CreateFolderDialog("probe");
        try { dlg.GetOptions(out uint opts); return opts; }
        finally { Marshal.ReleaseComObject(dlg); }
    }

    /// <summary>The standard folder picker. Null when cancelled; <paramref name="error"/> is set when it could not be shown.</summary>
    public static string? PickFolder(string title, out string? error)
    {
        error = null;
        IFileOpenDialog? dlg = null;
        try
        {
            dlg = CreateFolderDialog(title);
            if (dlg.Show(IntPtr.Zero) != 0) return null;  // cancelled (HRESULT_FROM_WIN32(ERROR_CANCELLED)) or failed
            dlg.GetResult(out IShellItem item);
            try
            {
                item.GetDisplayName(0x80058000, out IntPtr p);  // SIGDN_FILESYSPATH
                try { return Marshal.PtrToStringUni(p); } finally { Marshal.FreeCoTaskMem(p); }
            }
            finally { Marshal.ReleaseComObject(item); }
        }
        catch (Exception e) { error = $"{e.GetType().Name}: {e.Message}"; return null; }
        finally { if (dlg != null) Marshal.ReleaseComObject(dlg); }
    }

    [ComImport, Guid("DC1C5A9C-E88A-4DDE-A5A1-60F82A20AEF7")]
    class FileOpenDialogCoClass { }

    [ComImport, Guid("43826D1E-E718-42EE-BC55-A1E261C37BFE"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IShellItem
    {
        void BindToHandler(IntPtr pbc, ref Guid bhid, ref Guid riid, out IntPtr ppv);
        void GetParent(out IShellItem ppsi);
        void GetDisplayName(uint sigdnName, out IntPtr ppszName);
        void GetAttributes(uint sfgaoMask, out uint psfgaoAttribs);
        void Compare(IShellItem psi, uint hint, out int piOrder);
    }

    // IModalWindow + IFileDialog + IFileOpenDialog, flattened in vtable order. Members we don't call
    // are declared with IntPtr parameters.
    [ComImport, Guid("D57C7288-D4AD-4768-BE02-9D969532D960"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IFileOpenDialog
    {
        [PreserveSig] int Show(IntPtr hwndOwner);
        void SetFileTypes(uint cFileTypes, IntPtr rgFilterSpec);
        void SetFileTypeIndex(uint iFileType);
        void GetFileTypeIndex(out uint piFileType);
        void Advise(IntPtr pfde, out uint pdwCookie);
        void Unadvise(uint dwCookie);
        void SetOptions(uint fos);
        void GetOptions(out uint pfos);
        void SetDefaultFolder(IShellItem psi);
        void SetFolder(IShellItem psi);
        void GetFolder(out IShellItem ppsi);
        void GetCurrentSelection(out IShellItem ppsi);
        void SetFileName([MarshalAs(UnmanagedType.LPWStr)] string pszName);
        void GetFileName([MarshalAs(UnmanagedType.LPWStr)] out string pszName);
        void SetTitle([MarshalAs(UnmanagedType.LPWStr)] string pszTitle);
        void SetOkButtonLabel([MarshalAs(UnmanagedType.LPWStr)] string pszText);
        void SetFileNameLabel([MarshalAs(UnmanagedType.LPWStr)] string pszLabel);
        void GetResult(out IShellItem ppsi);
        void AddPlace(IShellItem psi, uint fdap);
        void SetDefaultExtension([MarshalAs(UnmanagedType.LPWStr)] string pszDefaultExtension);
        void Close(int hr);
        void SetClientGuid(ref Guid guid);
        void ClearClientData();
        void SetFilter(IntPtr pFilter);
        void GetResults(out IntPtr ppenum);
        void GetSelectedItems(out IntPtr ppsai);
    }

    // ---- Handle-based file checks for the elevated installer (no check-then-use on paths) ----

    const uint Delete = 0x00010000, FileReadAttributes = 0x80, GenericRead = 0x80000000;
    const uint ShareAll = 7;  // read | write | delete
    const uint OpenExisting = 3;
    const uint FlagBackupSemantics = 0x02000000, FlagOpenReparsePoint = 0x00200000;
    public const int ErrorFileNotFound = 2, ErrorPathNotFound = 3, ErrorAccessDenied = 5, ErrorSharingViolation = 32;

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern SafeFileHandle CreateFileW(string name, uint access, uint share, IntPtr security, uint disposition, uint flags, IntPtr template);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern uint GetFinalPathNameByHandleW(SafeFileHandle h, StringBuilder buffer, uint size, uint flags);

    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool SetFileInformationByHandle(SafeFileHandle h, int infoClass, ref int info, uint size);

    /// <summary>The handle's real path (symlinks and junctions resolved), without the \\?\ prefix, or null.</summary>
    public static string? FinalPath(SafeFileHandle h)
    {
        var sb = new StringBuilder(1024);
        uint n = GetFinalPathNameByHandleW(h, sb, (uint)sb.Capacity, 0);  // FILE_NAME_NORMALIZED | VOLUME_NAME_DOS
        if (n == 0 || n >= sb.Capacity) return null;
        string p = sb.ToString();
        if (p.StartsWith(@"\\?\UNC\", StringComparison.Ordinal)) return @"\\" + p[8..];
        return p.StartsWith(@"\\?\", StringComparison.Ordinal) ? p[4..] : p;
    }

    /// <summary>The real path of a folder, resolved through its own handle, or null.</summary>
    public static string? FinalDirectoryPath(string dir)
    {
        using var h = CreateFileW(dir, FileReadAttributes, ShareAll, IntPtr.Zero, OpenExisting, FlagBackupSemantics, IntPtr.Zero);
        return h.IsInvalid ? null : FinalPath(h);
    }

    /// <summary>
    /// Opens an existing file without following a link at its own name (the handle is the link itself),
    /// with delete access. Null if it does not exist; throws Win32Exception-mapped IO errors otherwise.
    /// </summary>
    public static SafeFileHandle? OpenForDelete(string path) => OpenExistingFile(path, Delete | FileReadAttributes, ShareAll);

    /// <summary>Opens an existing file for reading, without following a link at its own name. Null if it does not exist.</summary>
    public static SafeFileHandle? OpenForRead(string path) => OpenExistingFile(path, GenericRead, ShareAll);

    /// <summary>
    /// Like <see cref="OpenForDelete"/>, with read access and nobody else able to write, rename or delete the
    /// file while the handle is open.
    /// </summary>
    public static SafeFileHandle? OpenForReplace(string path) => OpenExistingFile(path, Delete | GenericRead | FileReadAttributes, 1 /* share read */);

    static SafeFileHandle? OpenExistingFile(string path, uint access, uint share)
    {
        var h = CreateFileW(path, access, share, IntPtr.Zero, OpenExisting, FlagOpenReparsePoint, IntPtr.Zero);
        if (!h.IsInvalid) return h;
        int e = Marshal.GetLastWin32Error();
        h.Dispose();
        if (e is ErrorFileNotFound or ErrorPathNotFound) return null;
        if (e == ErrorAccessDenied) throw new UnauthorizedAccessException();
        throw new IOException($"open failed ({e})", e);
    }

    /// <summary>Creates a new file (never opens an existing name), with delete access so it can be undone through the handle.</summary>
    public static SafeFileHandle CreateNewFile(string path)
    {
        var h = CreateFileW(path, 0x40000000 /* GENERIC_WRITE */ | Delete | FileReadAttributes, 0, IntPtr.Zero, 1 /* CREATE_NEW */, 0x80 /* NORMAL */, IntPtr.Zero);
        if (!h.IsInvalid) return h;
        int e = Marshal.GetLastWin32Error();
        h.Dispose();
        if (e == ErrorAccessDenied) throw new UnauthorizedAccessException();
        throw new IOException($"create failed ({e})", e);
    }

    /// <summary>Marks the handle's file for deletion when it closes (or cancels that).</summary>
    public static bool SetDeleteOnClose(SafeFileHandle h, bool on)
    {
        int flag = on ? 1 : 0;
        return SetFileInformationByHandle(h, 4 /* FileDispositionInfo */, ref flag, 4);
    }

    [StructLayout(LayoutKind.Sequential, Pack = 4)]  // FILETIME is two DWORDs
    struct ByHandleFileInformation
    {
        public uint FileAttributes;
        public long CreationTime, LastAccessTime, LastWriteTime;
        public uint VolumeSerialNumber, FileSizeHigh, FileSizeLow, NumberOfLinks, FileIndexHigh, FileIndexLow;
    }

    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool GetFileInformationByHandle(SafeFileHandle h, out ByHandleFileInformation info);

    /// <summary>True if the handle's file is a reparse point (a link); true too when that cannot be read.</summary>
    public static bool IsReparsePoint(SafeFileHandle h) =>
        !GetFileInformationByHandle(h, out var info) || (info.FileAttributes & 0x400) != 0;

    /// <summary>
    /// Opens an existing file for reading and writing, without following a link at its own name and
    /// without letting anyone else write while it is open. Null if it does not exist.
    /// </summary>
    public static SafeFileHandle? OpenForEdit(string path)
    {
        var h = CreateFileW(path, 0x80000000 /* GENERIC_READ */ | 0x40000000 /* GENERIC_WRITE */ | FileReadAttributes, 1 /* share read */, IntPtr.Zero, OpenExisting, FlagOpenReparsePoint, IntPtr.Zero);
        if (!h.IsInvalid) return h;
        int e = Marshal.GetLastWin32Error();
        h.Dispose();
        if (e is ErrorFileNotFound or ErrorPathNotFound) return null;
        if (e == ErrorAccessDenied) throw new UnauthorizedAccessException();
        throw new IOException($"open for edit failed ({e})", e);
    }
}
