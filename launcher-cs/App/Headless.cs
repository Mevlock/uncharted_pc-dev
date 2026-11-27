// SPDX-License-Identifier: GPL-3.0-or-later
using System.Runtime.InteropServices;
using Uncharted.Logic;

namespace Uncharted.Launcher;

/// <summary>What runs without the window: --play (play_without_window), message boxes.</summary>
static class Headless
{
    /// <summary>The port's version this launcher belongs to: the build's, else the one the tables were made from (the
    /// Python launcher's VERSION in the same tree).</summary>
    public static string PortVersion(Paths p) =>
        BuildInfo.Version != "dev" ? BuildInfo.Version.TrimStart('v', 'V') : (string)Tables.Launcher["version"]!;

    public static void Message(string text, bool error = true)
    {
        if (OperatingSystem.IsWindows()) MessageBoxW(IntPtr.Zero, text, "Uncharted", error ? 0x10u : 0x40u);
        else Console.Error.WriteLine(text);
    }

    [DllImport("user32", CharSet = CharSet.Unicode)] static extern int MessageBoxW(IntPtr h, string text, string caption, uint flags);

    /// <summary>--play [u1|u2|u3] (also /u2 -u2 --u2): the game with the saved settings; output to the console when
    /// there is one and to &lt;saves folder&gt;/last_run.log.</summary>
    public static int Play(Paths p, string[] args)
    {
        if (Versions.RepairInterrupted(p.PortDir) is { } repaired && repaired.Contains("could not")) Message(repaired);
        var ls = LauncherSettings.Load(p);
        var s = ls.S;
        var after = args.SkipWhile(a => a != "--play").Skip(1).Select(a => a.TrimStart('/', '-').ToLowerInvariant());
        var game = after.FirstOrDefault(a => Tables.GameKeys.Contains(a));
        var savedStart = GameFiles.Str(s, "start");
        if (game != null) s["start"] = game;
        var start = GameFiles.Str(s, "start");
        if (!GameFiles.Available(s, start))
        {
            // The game is not where the settings say: a folder picker instead of the launcher's window.
            if (!AskGameFolder(s, start)) return 0;
            try
            {
                var copy = (System.Text.Json.Nodes.JsonObject)s.DeepClone();
                copy["start"] = savedStart;
                Directory.CreateDirectory(Path.GetDirectoryName(p.ConfigFile)!);
                Store.WriteAtomic(p.ConfigFile, LauncherSettings.Serialize(copy));
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        }
        var (folder, _) = GameEnv.LogLocation(p, s);
        using var log = GameEnv.OpenRunLog(folder);
        GameEnv.WriteLogText(log, GameEnv.LogHeader(p, s, PortVersion(p)));
        var env = GameEnv.Build(p, s);
        using var run = GameRun.Start(p, env);
        var done = new ManualResetEventSlim();
        int code = 0;
        run.OnLine += line =>
        {
            if (!line.StartsWith("PREP ")) lock (log) GameEnv.WriteLogText(log, line);
            try { Console.Out.Write(line); } catch { }
        };
        run.OnExit += c => { code = c; done.Set(); };
        run.Begin();
        done.Wait();
        return code;
    }

    /// <summary>place_game_folder: the chosen folder as the collection's folder, or as that game's own one.</summary>
    public static bool PlaceGameFolder(System.Text.Json.Nodes.JsonObject s, string folder, string key)
    {
        folder = folder.Trim();
        if (folder.Length == 0) return false;
        foreach (var name in new[] { "game_dir", "game_dir_" + key })
        {
            var tried = (System.Text.Json.Nodes.JsonObject)s.DeepClone();
            tried["game_dir"] = ""; tried["game_dir_" + key] = ""; tried[name] = folder;
            if (GameFiles.Available(tried, key))
            {
                s[name] = folder;
                if (name == "game_dir") s["game_dir_" + key] = "";
                return true;
            }
        }
        return false;
    }

    static bool AskGameFolder(System.Text.Json.Nodes.JsonObject s, string key)
    {
        if (!OperatingSystem.IsWindows()) return false;
        while (true)
        {
            var chosen = FolderPicker.Pick(IntPtr.Zero, "Uncharted: The folder with eboot.bin");
            if (chosen == null) return false;
            if (PlaceGameFolder(s, chosen, key)) return true;
            Message("Choose the game folder with eboot.bin.");
        }
    }
}

/// <summary>The system's folder picker without a window of our own (IFileOpenDialog).</summary>
static class FolderPicker
{
    public static string? Pick(IntPtr owner, string title)
    {
        var dlg = (IFileOpenDialog)new FileOpenDialogRCW();
        try
        {
            dlg.GetOptions(out var o);
            dlg.SetOptions(o | 0x40 | 0x20 | 0x1000);
            dlg.SetTitle(title);
            if (dlg.Show(owner) != 0) return null;
            dlg.GetResult(out var item);
            item.GetDisplayName(0x80058000, out var path);
            return path;
        }
        catch { return null; }
        finally { Marshal.ReleaseComObject(dlg); }
    }

    [ComImport, Guid("DC1C5A9C-E88A-4dde-A5A1-60F82A20AEF7")] class FileOpenDialogRCW { }
    [ComImport, Guid("43826D1E-E718-42EE-BC55-A1E261C37BFE"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IShellItem
    {
        void BindToHandler(); void GetParent();
        void GetDisplayName(uint sigdn, [MarshalAs(UnmanagedType.LPWStr)] out string name);
        void GetAttributes(); void Compare();
    }
    [ComImport, Guid("d57c7288-d4ad-4768-be02-9d969532d960"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IFileOpenDialog
    {
        [PreserveSig] int Show(IntPtr parent);
        void SetFileTypes(uint n, IntPtr specs);
        void SetFileTypeIndex(uint i); void GetFileTypeIndex(out uint i);
        void Advise(); void Unadvise();
        void SetOptions(uint o); void GetOptions(out uint o);
        void SetDefaultFolder(IShellItem i); void SetFolder(IShellItem i); void GetFolder(out IShellItem i); void GetCurrentSelection(out IShellItem i);
        void SetFileName([MarshalAs(UnmanagedType.LPWStr)] string n); void GetFileName([MarshalAs(UnmanagedType.LPWStr)] out string n);
        void SetTitle([MarshalAs(UnmanagedType.LPWStr)] string t);
        void SetOkButtonLabel([MarshalAs(UnmanagedType.LPWStr)] string t); void SetFileNameLabel([MarshalAs(UnmanagedType.LPWStr)] string t);
        void GetResult(out IShellItem i);
    }
}
