// SPDX-License-Identifier: GPL-3.0-or-later
// The same as launcher/uncharted_launcher.py create_shortcut (ctypes): keep both in step.
using System.Runtime.InteropServices;
using System.Text;

namespace Uncharted.Logic;

/// <summary>A Windows shortcut (.lnk) made through the shell's own IShellLinkW and IPersistFile: the paths are handed
/// over as values, never put into a script or a command line, so no folder name ("$(...)", "Drake’s") can run as code
/// or break the shortcut.</summary>
public static class ShellLink
{
    public static void Create(string link, string target, string arguments, string workingDir, string iconPath, int iconIndex = 0)
    {
        if (!OperatingSystem.IsWindows()) throw new PlatformNotSupportedException("shortcuts are made on Windows only");
        var sl = (IShellLinkW)new ShellLinkCoClass();
        try
        {
            sl.SetPath(target);
            sl.SetArguments(arguments);
            sl.SetWorkingDirectory(workingDir);
            sl.SetIconLocation(iconPath, iconIndex);
            ((IPersistFile)sl).Save(link, true);
        }
        finally { Marshal.FinalReleaseComObject(sl); }
    }

    /// <summary>(target, arguments, working folder, icon) of a shortcut (tests).</summary>
    public static (string Target, string Arguments, string WorkingDir, string Icon) Read(string link)
    {
        if (!OperatingSystem.IsWindows()) throw new PlatformNotSupportedException("shortcuts are read on Windows only");
        var sl = (IShellLinkW)new ShellLinkCoClass();
        try
        {
            ((IPersistFile)sl).Load(link, 0);
            var target = new StringBuilder(32768); var args = new StringBuilder(32768); var dir = new StringBuilder(32768); var icon = new StringBuilder(32768);
            sl.GetPath(target, target.Capacity, IntPtr.Zero, 0x4 /*SLGP_RAWPATH*/);
            sl.GetArguments(args, args.Capacity);
            sl.GetWorkingDirectory(dir, dir.Capacity);
            sl.GetIconLocation(icon, icon.Capacity, out _);
            return (target.ToString(), args.ToString(), dir.ToString(), icon.ToString());
        }
        finally { Marshal.FinalReleaseComObject(sl); }
    }

    [ComImport, Guid("00021401-0000-0000-C000-000000000046")] class ShellLinkCoClass { }

    [ComImport, Guid("000214F9-0000-0000-C000-000000000046"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IShellLinkW
    {
        void GetPath([Out, MarshalAs(UnmanagedType.LPWStr)] StringBuilder file, int size, IntPtr findData, uint flags);
        void GetIDList(out IntPtr idl);
        void SetIDList(IntPtr idl);
        void GetDescription([Out, MarshalAs(UnmanagedType.LPWStr)] StringBuilder name, int size);
        void SetDescription([MarshalAs(UnmanagedType.LPWStr)] string name);
        void GetWorkingDirectory([Out, MarshalAs(UnmanagedType.LPWStr)] StringBuilder dir, int size);
        void SetWorkingDirectory([MarshalAs(UnmanagedType.LPWStr)] string dir);
        void GetArguments([Out, MarshalAs(UnmanagedType.LPWStr)] StringBuilder args, int size);
        void SetArguments([MarshalAs(UnmanagedType.LPWStr)] string args);
        void GetHotkey(out short hotkey);
        void SetHotkey(short hotkey);
        void GetShowCmd(out int showCmd);
        void SetShowCmd(int showCmd);
        void GetIconLocation([Out, MarshalAs(UnmanagedType.LPWStr)] StringBuilder path, int size, out int index);
        void SetIconLocation([MarshalAs(UnmanagedType.LPWStr)] string path, int index);
        void SetRelativePath([MarshalAs(UnmanagedType.LPWStr)] string path, uint reserved);
        void Resolve(IntPtr hwnd, uint flags);
        void SetPath([MarshalAs(UnmanagedType.LPWStr)] string file);
    }

    [ComImport, Guid("0000010b-0000-0000-C000-000000000046"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IPersistFile
    {
        void GetClassID(out Guid clsid);
        [PreserveSig] int IsDirty();
        void Load([MarshalAs(UnmanagedType.LPWStr)] string file, uint mode);
        void Save([MarshalAs(UnmanagedType.LPWStr)] string file, [MarshalAs(UnmanagedType.Bool)] bool remember);
        void SaveCompleted([MarshalAs(UnmanagedType.LPWStr)] string file);
        void GetCurFile([MarshalAs(UnmanagedType.LPWStr)] out string file);
    }
}
