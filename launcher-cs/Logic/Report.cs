// SPDX-License-Identifier: GPL-3.0-or-later
using System.IO.Compression;
using System.Text;
using System.Text.Json.Nodes;

namespace Uncharted.Logic;

/// <summary>Report a problem: one zip with what a report needs (the last game logs, the settings files, the
/// launcher's own log, the switcher's log, a short system summary). Nothing is sent anywhere: the player attaches it.</summary>
public static class Report
{
    public static string Make(Paths p, JsonObject s, string version, string launcherLog, int vramMib, string toFolder)
    {
        Directory.CreateDirectory(toFolder);
        var zipPath = Path.Combine(toFolder, $"uncharted-report-{DateTime.Now:yyyy-MM-dd_HHmm}.zip");
        if (File.Exists(zipPath)) File.Delete(zipPath);
        using var zip = ZipFile.Open(zipPath, ZipArchiveMode.Create);
        void Add(string file, string name)
        {
            try
            {
                if (!File.Exists(file)) return;
                using var src = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
                using var dst = zip.CreateEntry(name, CompressionLevel.Optimal).Open();
                src.CopyTo(dst);
            }
            catch (IOException) { }
        }
        var (logDir, _) = GameEnv.LogLocation(p, s);
        Add(Path.Combine(logDir, "last_run.log"), "last_run.log");
        for (int n = 1; n < 5; n++) Add(Path.Combine(logDir, $"last_run.{n}.log"), $"last_run.{n}.log");
        Add(p.IniPath, "bbport.ini");
        Add(p.InputIniPath, "input.ini");
        Add(p.ConfigFile, "launcher_settings.json");
        Add(launcherLog, "launcher.log");
        Add(Versions.SwitchLogPath, "uncharted-switch.log");
        Add(Path.Combine(p.PortDir, "commit.txt"), "commit.txt");
        Add(Path.Combine(p.PortDir, Versions.ReleaseFile), "release.txt");
        var info = new StringBuilder();
        info.AppendLine($"Port: {version} in {p.PortDir}");
        info.AppendLine($"Windows: {Environment.OSVersion.VersionString}, {Environment.ProcessorCount} CPU threads, {(Environment.Is64BitOperatingSystem ? "64-bit" : "32-bit")}");
        if (SystemInfo.DisplayMode() is { } d) info.AppendLine($"Main display: {d.W} x {d.H} at {d.Hz} Hz");
        info.AppendLine(vramMib > 0 ? $"Graphics card memory: {vramMib} MiB" : "Graphics card memory: not known (integrated or not detected)");
        foreach (var g in Tables.GameKeys)
        {
            var folder = GameFiles.GameFolder(s, g);
            var gi = GameFiles.Info(folder);
            info.AppendLine($"{g}: " + (gi == null ? "no game folder" : $"{gi.Id} {gi.Version}, game code {GameFiles.GameCode(s, g) ?? "?"}, shaders prepared: {Shaders.Prepared(p, s, g)?.ToString() ?? "no list"}"));
        }
        using (var w = new StreamWriter(zip.CreateEntry("system.txt").Open(), new UTF8Encoding(false))) w.Write(info.ToString());
        return zipPath;
    }
}
