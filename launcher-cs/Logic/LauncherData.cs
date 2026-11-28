// SPDX-License-Identifier: GPL-3.0-or-later
// Where the launcher keeps its own working data (launcher.log, the WebView2 folder webview\, the cover and music
// caches art\): <user dir>\launcher in the installation, beside the saves (user_dir when set, else <DataDir>\user),
// so a portable copy carries it and the version switcher keeps it (user\ is player data, never moved). When that
// folder cannot be made or written (an installation in Program Files, a read-only folder) the per-user folder is
// used, as before: %LOCALAPPDATA%\Uncharted\launcher (Linux: ~/.cache/uncharted-launcher).
using System.Text.Json.Nodes;

namespace Uncharted.Logic;

public static class LauncherData
{
    /// <summary>The per-user folder of older launchers, the fallback.</summary>
    public static string Fallback()
    {
        if (OperatingSystem.IsWindows())
            return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Uncharted", "launcher");
        var xdg = Environment.GetEnvironmentVariable("XDG_CACHE_HOME");
        return Path.Combine(string.IsNullOrEmpty(xdg) ? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".cache") : xdg, "uncharted-launcher");
    }

    /// <summary>The folder for this user dir (the user_dir setting, "" for the default &lt;DataDir&gt;\user), and why.
    /// The first that can be made and written: &lt;user dir&gt;\launcher, else the fallback.</summary>
    public static (string Dir, string Why) Choose(string userDirSetting, string defaultUserDir, string fallback)
    {
        var user = userDirSetting.Trim().Length > 0 ? userDirSetting.Trim() : defaultUserDir;
        var dir = Path.Combine(Path.GetFullPath(user), "launcher");
        if (Writable(dir)) return (dir, "beside the saves");
        Directory.CreateDirectory(fallback);
        return (fallback, $"{dir} cannot be written: the per-user folder");
    }

    /// <summary>True when the folder exists or can be made and a file can be written in it (the check file removed).</summary>
    public static bool Writable(string dir)
    {
        try
        {
            Directory.CreateDirectory(dir);
            var probe = Path.Combine(dir, $".write-check-{Environment.ProcessId}");
            File.WriteAllText(probe, "");
            File.Delete(probe);
            return true;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or NotSupportedException or ArgumentException) { return false; }
    }

    /// <summary>The user_dir setting from the launcher's settings file, read before the settings are loaded ("" when
    /// unset or unreadable).</summary>
    public static string PeekUserDir(string settingsFile)
    {
        try { return File.Exists(settingsFile) && LauncherSettings.ParseObject(File.ReadAllText(settingsFile)) is { } o && o["user_dir"] is JsonValue v && v.TryGetValue<string>(out var s) ? s : ""; }
        catch (Exception) { return ""; }
    }
}
