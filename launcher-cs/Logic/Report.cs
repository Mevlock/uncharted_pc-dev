// SPDX-License-Identifier: GPL-3.0-or-later
using System.IO.Compression;
using System.Text;
using System.Text.Json.Nodes;

namespace Uncharted.Logic;

/// <summary>Report a problem: one zip with what a report needs (the last game logs, the settings files, the
/// launcher's own log, the switcher's log, a short system summary). Nothing is sent anywhere: the player attaches it.
/// Every text in it goes through Privacy (the Windows user name and the home folder out); the settings file loses the
/// paths of the player's own cover pictures and the window's place.</summary>
public static class Report
{
    public static string Make(Paths p, JsonObject s, string version, string launcherLog, int vramMib, string toFolder)
    {
        Directory.CreateDirectory(toFolder);
        var zipPath = Path.Combine(toFolder, $"uncharted-report-{DateTime.Now:yyyy-MM-dd_HHmm}.zip");
        if (File.Exists(zipPath)) File.Delete(zipPath);
        using var zip = ZipFile.Open(zipPath, ZipArchiveMode.Create);
        void Write(string name, string text)
        {
            using var w = new StreamWriter(zip.CreateEntry(name, CompressionLevel.Optimal).Open(), new UTF8Encoding(false));
            w.Write(Privacy.Clean(text));
        }
        void Add(string file, string name, Func<string, string>? edit = null)
        {
            string text;
            try
            {
                if (!File.Exists(file)) return;
                using var src = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
                using var r = new StreamReader(src, new UTF8Encoding(false), true);
                text = r.ReadToEnd();
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return; }
            Write(name, edit != null ? edit(text) : text);
        }
        var (logDir, _) = GameEnv.LogLocation(p, s);
        Add(Path.Combine(logDir, "last_run.log"), "last_run.log");
        for (int n = 1; n < 5; n++) Add(Path.Combine(logDir, $"last_run.{n}.log"), $"last_run.{n}.log");
        Add(p.IniPath, "bbport.ini");
        Add(p.InputIniPath, "input.ini");
        Add(p.ConfigFile, "launcher_settings.json", SettingsForReport);
        Add(launcherLog, "launcher.log");
        Add(Versions.SwitchLogPath, "uncharted-switch.log");
        Add(Path.Combine(p.PortDir, "commit.txt"), "commit.txt");
        Add(Path.Combine(p.PortDir, Versions.ReleaseFile), "release.txt");
        // The game's crash dump (a fault, or the graphics card lost), with the user and PC names masked in place
        // (binary: Privacy.MaskBinary keeps its layout). Its time goes into system.txt, to match it with a log.
        var dump = Path.Combine(logDir, "crash.dmp");
        DateTime? dumpTime = null;
        try
        {
            if (File.Exists(dump))
            {
                byte[] bytes;
                using (var src = new FileStream(dump, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                {
                    bytes = new byte[src.Length];
                    src.ReadExactly(bytes);
                }
                Privacy.MaskBinary(bytes);
                using var dst = zip.CreateEntry("crash.dmp", CompressionLevel.Optimal).Open();
                dst.Write(bytes);
                dumpTime = File.GetLastWriteTime(dump);
            }
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        var info = new StringBuilder();
        info.AppendLine($"Port: {version} in {p.PortDir}");
        info.AppendLine(dumpTime is { } dt ? $"Crash dump: crash.dmp written {dt:yyyy-MM-dd HH:mm:ss}" : "Crash dump: none");
        info.AppendLine($"Windows: {Environment.OSVersion.VersionString}, {Environment.ProcessorCount} CPU threads, {(Environment.Is64BitOperatingSystem ? "64-bit" : "32-bit")}");
        if (SystemInfo.DisplayMode() is { } d) info.AppendLine($"Main display: {d.W} x {d.H} at {d.Hz} Hz");
        info.AppendLine(vramMib > 0 ? $"Graphics card memory: {vramMib} MiB" : "Graphics card memory: not known (integrated or not detected)");
        foreach (var g in Tables.GameKeys)
        {
            var folder = GameFiles.GameFolder(s, g);
            var gi = GameFiles.Info(folder);
            info.AppendLine($"{g}: " + (gi == null ? "no game folder" : $"{gi.Id} {gi.Version}, game code {GameFiles.GameCode(s, g) ?? "?"}, shaders prepared: {Shaders.Prepared(p, s, g)?.ToString() ?? "no list"}"));
        }
        Write("system.txt", info.ToString());
        return zipPath;
    }

    /// <summary>settings.json for the report: the cover pictures' paths (often in the player's Pictures) only as "a picture
    /// of your own", the window's place (the monitor layout) left out. Text that is no JSON object is kept as it is.</summary>
    public static string SettingsForReport(string text)
    {
        JsonObject o;
        try { o = LauncherSettings.ParseObject(text); }
        catch (Exception e) when (e is System.Text.Json.JsonException or ArgumentException or InvalidOperationException) { return text; }
        o.Remove("window_place");
        foreach (var key in o.Select(kv => kv.Key).Where(k => k.StartsWith("art_") && k != "art_crops").ToList())
            if (o[key] is JsonValue v && v.TryGetValue<string>(out var path) && path.Length > 0) o[key] = "(a picture of your own)";
        return o.ToJsonString(new System.Text.Json.JsonSerializerOptions { WriteIndented = true });
    }
}
