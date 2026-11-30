// SPDX-License-Identifier: GPL-3.0-or-later
// Port of uncharted_launcher.py game_environment, log_header, log_location, open_run_log, display_mode, detect_vram.
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;

namespace Uncharted.Logic;

public static class GameEnv
{
    /// <summary>The environment run.py starts with (the options' BB_* variables are run.py's, from bbport.ini).
    /// Names compare without case, as Windows does. vramMib: the card's memory once known (0: not yet).</summary>
    public static Dictionary<string, string> Build(Paths p, JsonObject s, string? start = null, int vramMib = 0,
                                                   IDictionary<string, string>? baseEnv = null)
    {
        var env = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        if (baseEnv != null) foreach (var (k, v) in baseEnv) env[k] = v;
        else foreach (System.Collections.DictionaryEntry e in Environment.GetEnvironmentVariables()) env[(string)e.Key] = (string?)e.Value ?? "";
        try
        {
            Controls.ImportGameControls(p, s);   // (the in-game menu changed them since: kept)
            env["BB_INPUT_CONFIG"] = Controls.WriteInputIni(p, s);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        start ??= GameFiles.Str(s, "start");
        var gameDir = GameFiles.Str(s, "game_dir");
        env["BB_GAME_DIR"] = gameDir.Length > 0 ? gameDir : GameFiles.GameFolder(s, start);
        foreach (var key in Tables.GameKeys)
            if (GameFiles.Str(s, "game_dir_" + key).Trim().Length > 0)
                env["BB_GAME_DIR_" + key.ToUpperInvariant()] = GameFiles.GameFolder(s, key);
        env["BB_EXE"] = start;
        // Linux: the FSR 4 files are in the data folder (Paths.Fsr4Dir; the game's default is fsr4_shaders beside it,
        // the AppImage's read-only image). Windows keeps the game's default.
        if (!OperatingSystem.IsWindows()) env["BB_FSR4_DIR"] = p.Fsr4Dir;
        if (start == "u1") env["BB_SKIP_COLLECTION_MENU"] = "1";
        var userDir = GameFiles.Str(s, "user_dir");
        if (userDir.Length > 0) env["BB_USER_DIR"] = userDir;
        if (vramMib != 0) env["BB_GPU_VRAM_MIB"] = vramMib.ToString();
        if (Shaders.List(p, start) is { } lists && GameFiles.UnsupportedVersion(s, start).Length == 0)
        {
            env["BB_VARIANT_SHIP"] = lists.Ship;
            if (File.Exists(lists.Keys)) env["BB_KEY_LIST"] = lists.Keys;
            if (GameFiles.ShaderLocations(lists.Ship, s, start) is { } loc && File.Exists(loc)) env["BB_SHADER_LOCATIONS"] = loc;
            var tiling = Path.Combine(p.ShadersDir, $"tiling_pipelines_{start}.txt");
            if (File.Exists(tiling)) env["BB_TILING_LIST"] = tiling;
            var compute = Path.Combine(p.ShadersDir, $"{start}_compute_keys.txt");
            if (File.Exists(compute)) env["BB_COMPUTE_LIST"] = compute;
        }
        foreach (var item in Py.Split(GameFiles.Str(s, "extra_env")))
        {
            var i = item.IndexOf('=');
            if (i >= 0) env[item[..i]] = item[(i + 1)..];
        }
        env["PYTHONUNBUFFERED"] = "1";
        env["PYTHONIOENCODING"] = "utf-8";
        env["PYTHONUTF8"] = "1";
        return env;
    }

    /// <summary>The first lines of last_run.log: which build, from which folder, started which game.</summary>
    public static string LogHeader(Paths p, JsonObject s, string version, string? start = null)
    {
        string commit = "";
        try { commit = File.ReadAllText(Path.Combine(p.PortDir, "commit.txt")).Trim(); } catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        var build = commit.Length > 0 ? $"{version} ({commit})" : version;
        var userDir = GameFiles.Str(s, "user_dir");
        var saves = userDir.Length > 0 ? PyPath(userDir) : p.UserDir;
        start ??= GameFiles.Str(s, "start");
        var info = start.Length > 0 ? GameFiles.Info(GameFiles.GameFolder(s, start)) : null;
        var game = info != null ? $"Game: {info.Id} version {info.Version}" : "Game: folder not found";
        if (info != null)
        {
            var code = GameFiles.GameCode(s, start);
            var lists = Shaders.List(p, start);
            var locations = lists is { } l ? GameFiles.ShaderLocations(l.Ship, s, start) : null;
            if (code == "")
            {
                // an executable none of the known builds matches: its hash in the log answers which file it is
                var exe = GameFiles.Executable(s, start);
                game += $" (game code unknown, executable {(exe != null ? Path.GetFileName(exe) : "?")} sha1 {(exe != null ? GameFiles.ExecutableHash(exe) : "?")})";
            }
            else if (code is { Length: > 0 }) game += $" (game code {code})";
            game += locations != null ? $"; shader locations {Path.GetFileName(locations)}"
                : GameFiles.NeedsIndexScan(s, start) ? "; no shipped shader index: the game files are scanned once (Advanced override)"
                : "; shader preparation off: no index for it";
        }
        var cache = p.GetEnv("BB_GPU_CACHE_DIR") is { Length: > 0 } c ? c : Path.Combine(p.UserDir, "cache");
        foreach (var item in Py.Split(GameFiles.Str(s, "extra_env")))
            if (item.StartsWith("BB_GPU_CACHE_DIR=")) cache = item[(item.IndexOf('=') + 1)..];
        // (players post this log: the Windows user name and the home folder out, Privacy)
        return Privacy.Clean($"Port: Uncharted {build} in {p.PortDir}, starting {start}\nFolders: saves {saves}, shader cache {cache}\n{game}\n");
    }

    /// <summary>str(pathlib.Path(text)) on Windows: forward slashes turned round, repeated separators and "." parts
    /// dropped, no trailing separator (except a root).</summary>
    public static string PyPath(string text)
    {
        if (!OperatingSystem.IsWindows()) return text.Length > 1 ? text.TrimEnd('/') : text;
        var t = text.Replace('/', '\\');
        string prefix = "";
        if (t.StartsWith("\\\\")) { prefix = "\\\\"; t = t[2..]; }
        else if (t.Length >= 2 && t[1] == ':') { prefix = t[..2]; t = t[2..]; if (t.StartsWith('\\')) { prefix += "\\"; t = t.TrimStart('\\'); } }
        else if (t.StartsWith('\\')) { prefix = "\\"; t = t.TrimStart('\\'); }
        var parts = t.Split('\\', StringSplitOptions.RemoveEmptyEntries).Where(x => x != ".");
        var joined = prefix + string.Join('\\', parts);
        return joined.Length == 0 ? "." : joined;
    }

    /// <summary>(folder, file) of last_run.log: the saves folder, else user/; file null while there is none.</summary>
    public static (string Folder, string? File) LogLocation(Paths p, JsonObject s)
    {
        var userDir = GameFiles.Str(s, "user_dir");
        var folder = userDir.Length > 0 ? PyPath(userDir) : p.UserDir;
        var log = Path.Combine(folder, "last_run.log");
        return (folder, File.Exists(log) ? log : null);
    }

    /// <summary>last_run.log for a new run; the previous ones move to last_run.1.log ... last_run.4.log.</summary>
    public static StreamWriter OpenRunLog(string dir, int keep = 5)
    {
        Directory.CreateDirectory(dir);
        for (int n = keep - 1; n > 0; n--)
        {
            var older = Path.Combine(dir, n > 1 ? $"last_run.{n - 1}.log" : "last_run.log");
            try { if (File.Exists(older)) File.Move(older, Path.Combine(dir, $"last_run.{n}.log"), true); } catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        }
        // A last_run.log that could not move (held without delete sharing: a game still shutting down, an antivirus) is
        // kept: the new run goes on after it instead of truncating the log it was meant to keep.
        var log = Path.Combine(dir, "last_run.log");
        var kept = File.Exists(log);
        // (text mode in Python: "\n" written as CRLF on Windows)
        var w = new StreamWriter(new FileStream(log, kept ? FileMode.Append : FileMode.Create, FileAccess.Write, FileShare.ReadWrite | FileShare.Delete),
                                 new UTF8Encoding(false)) { AutoFlush = true, NewLine = Environment.NewLine };
        if (kept) WriteLogText(w, "\n---- the previous log could not be moved to last_run.1.log: a new run starts here ----\n");
        return w;
    }

    /// <summary>Text into last_run.log: line ends as Windows has them, the user name and home folder out (Privacy).</summary>
    public static void WriteLogText(TextWriter w, string text) => w.Write(Privacy.Clean(text).Replace("\r\n", "\n").Replace("\n", Environment.NewLine));
}

public static class SystemInfo
{
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct DEVMODE
    {
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string dmDeviceName;
        public ushort dmSpecVersion, dmDriverVersion, dmSize, dmDriverExtra; public uint dmFields;
        public int dmPositionX, dmPositionY; public uint dmDisplayOrientation, dmDisplayFixedOutput;
        public short dmColor, dmDuplex, dmYResolution, dmTTOption, dmCollate;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string dmFormName;
        public ushort dmLogPixels; public uint dmBitsPerPel, dmPelsWidth, dmPelsHeight, dmDisplayFlags, dmDisplayFrequency;
        public uint dmICMMethod, dmICMIntent, dmMediaType, dmDitherType, dmReserved1, dmReserved2, dmPanningWidth, dmPanningHeight;
    }
    [DllImport("user32", CharSet = CharSet.Unicode)] static extern bool EnumDisplaySettingsW(string? name, int mode, ref DEVMODE dm);

    /// <summary>(width, height, refresh Hz) of the main display, or null.</summary>
    public static (int W, int H, int Hz)? DisplayMode()
    {
        if (!OperatingSystem.IsWindows()) return LinuxDisplayMode();
        try
        {
            var dm = new DEVMODE { dmSize = (ushort)Marshal.SizeOf<DEVMODE>() };
            if (EnumDisplaySettingsW(null, -1, ref dm)) return ((int)dm.dmPelsWidth, (int)dm.dmPelsHeight, (int)dm.dmDisplayFrequency);
        }
        catch { }
        return null;
    }

    // Linux: bb-probe --display-mode (SDL's desktop mode of the primary display in pixels, the size the game's fullscreen
    // takes: runtime_ultrawide.c, port_options.display_mode), kept for 10 s (the page asks for it often).
    static (int W, int H, int Hz)? linuxMode;
    static DateTime linuxModeAt;
    static (int W, int H, int Hz)? LinuxDisplayMode()
    {
        if (DateTime.UtcNow - linuxModeAt < TimeSpan.FromSeconds(10)) return linuxMode;
        linuxModeAt = DateTime.UtcNow;
        linuxMode = null;
        var port = Environment.GetEnvironmentVariable("UNCHARTED_PORT_DIR") is { Length: > 0 } d ? d : AppContext.BaseDirectory;
        var probe = new[] { Path.Combine(port, "bin", "bb-probe"), Path.Combine(port, "out", "bb-probe") }.FirstOrDefault(File.Exists);
        if (probe == null) return null;
        try
        {
            using var proc = Process.Start(new ProcessStartInfo(probe, "--display-mode")
            { RedirectStandardOutput = true, RedirectStandardError = true, UseShellExecute = false })!;
            var outTask = proc.StandardOutput.ReadToEndAsync(); _ = proc.StandardError.ReadToEndAsync();
            if (!proc.WaitForExit(10000)) { try { proc.Kill(true); } catch { } return null; }
            var m = Regex.Match(outTask.Result, @"(\d+)x(\d+)@(\d+)\s*$");
            if (proc.ExitCode == 0 && m.Success)
                linuxMode = (int.Parse(m.Groups[1].Value), int.Parse(m.Groups[2].Value), int.Parse(m.Groups[3].Value));
        }
        catch { }
        return linuxMode;
    }

    /// <summary>The sizes the main display has modes for (24 bits or more), [] when not known (display_modes).</summary>
    public static List<(int W, int H)> DisplayModes()
    {
        var sizes = new SortedSet<(int, int)>();
        if (!OperatingSystem.IsWindows()) return new();
        try
        {
            var dm = new DEVMODE { dmSize = (ushort)Marshal.SizeOf<DEVMODE>() };
            for (int i = 0; i < 4096 && EnumDisplaySettingsW(null, i, ref dm); i++)
                if (dm.dmBitsPerPel >= 24) sizes.Add(((int)dm.dmPelsWidth, (int)dm.dmPelsHeight));
        }
        catch { return new(); }
        return sizes.ToList();
    }

    public static int? RefreshRate() => DisplayMode() is { } m && m.Hz > 1 ? m.Hz : null;

    /// <summary>The largest device-local heap of the card the game uses, in MiB (0: unknown or integrated).</summary>
    public static int DetectVram(Paths p)
    {
        var exe = Path.Combine(p.PortDir, "bin", Paths.Exe("bb-gpu-capabilities"));
        if (!File.Exists(exe)) exe = Path.Combine(p.PortDir, "out", Paths.Exe("bb-gpu-capabilities"));
        try
        {
            using var proc = Process.Start(new ProcessStartInfo(exe, "--live-resolution")
            { RedirectStandardError = true, RedirectStandardOutput = true, UseShellExecute = false, CreateNoWindow = true })!;
            var errTask = proc.StandardError.ReadToEndAsync(); _ = proc.StandardOutput.ReadToEndAsync();
            if (!proc.WaitForExit(30000)) { try { proc.Kill(true); } catch { } return 0; }
            foreach (var line in errTask.Result.Split('\n'))
            {
                var m = Regex.Match(line.TrimEnd('\r'), @"^GPU: .+, (discrete|integrated or other), (\d+) MiB");
                if (m.Success) return m.Groups[1].Value == "discrete" ? int.Parse(m.Groups[2].Value) : 0;
            }
        }
        catch { }
        return 0;
    }

    public const int SmallCardMib = 7168;
}
