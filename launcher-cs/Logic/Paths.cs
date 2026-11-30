// SPDX-License-Identifier: GPL-3.0-or-later
namespace Uncharted.Logic;

/// <summary>Where things are (uncharted_launcher.py PORT_DIR, DATA_DIR, CONFIG_FILE, ...).</summary>
public sealed class Paths
{
    /// <summary>The port's folder: the launcher's own folder in a package (next to Uncharted.exe, bin/, run.py).
    /// UNCHARTED_PORT_DIR overrides it (a source tree, tests).</summary>
    public string PortDir { get; }
    /// <summary>BB_DATA_DIR, else the port's folder: user/, bbport.ini, input.ini, launcher_settings.json.</summary>
    public string DataDir { get; }
    public string AppDataConfigFile { get; }
    public string PortableFile => Path.Combine(DataDir, "launcher_settings.json");
    /// <summary>The launcher's settings: launcher_settings.json next to the launcher when it is there (portable), else
    /// %APPDATA%/uncharted-launcher/settings.json (Linux: ~/.config/uncharted-launcher/settings.json).</summary>
    public string ConfigFile { get; set; }
    public bool Portable => string.Equals(ConfigFile, PortableFile, StringComparison.OrdinalIgnoreCase);

    public Paths(string? portDir = null, IDictionary<string, string>? env = null)
    {
        string? Env(string n) => env != null ? (env.TryGetValue(n, out var v) ? v : null) : Environment.GetEnvironmentVariable(n);
        PortDir = Path.GetFullPath(portDir ?? Env("UNCHARTED_PORT_DIR") ?? AppContext.BaseDirectory.TrimEnd('\\', '/'));
        DataDir = Env("BB_DATA_DIR") is { Length: > 0 } d ? d : PortDir;
        // (expanduser, not the profile folder: started without APPDATA the launcher still opens)
        // Linux: the XDG config folder ($XDG_CONFIG_HOME, else ~/.config), not the home folder itself.
        var appData = Env("APPDATA") is { Length: > 0 } a ? a
            : !OperatingSystem.IsWindows() ? (Env("XDG_CONFIG_HOME") is { Length: > 0 } x ? x
                : Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".config"))
            : Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        AppDataConfigFile = Path.Combine(appData, "uncharted-launcher", "settings.json");
        ConfigFile = File.Exists(PortableFile) ? PortableFile : AppDataConfigFile;
        Environment_ = env;
    }

    /// <summary>The environment these paths were made with (null: the process's).</summary>
    public IDictionary<string, string>? Environment_ { get; }
    public string? GetEnv(string name) =>
        Environment_ != null ? (Environment_.TryGetValue(name, out var v) ? v : null) : Environment.GetEnvironmentVariable(name);

    public string IniPath => GetEnv("BB_CONFIG") is { Length: > 0 } c ? c : Path.Combine(DataDir, "bbport.ini");
    public string InputIniPath => GetEnv("BB_INPUT_CONFIG") is { Length: > 0 } c ? c : Path.Combine(DataDir, "input.ini");
    public string ShadersDir => Path.Combine(PortDir, "shaders");
    public string UserDir => Path.Combine(DataDir, "user");
    public string VersionsDir => Path.Combine(PortDir, "versions");
    public string UpdateDir => Path.Combine(Path.GetTempPath(), "uncharted-update");
    /// <summary>The FSR 4 files (the launcher's download, the game's BB_FSR4_DIR). Windows: beside the port, as before;
    /// Linux: in the data folder (the AppImage's port folder is its read-only image; DataDir is writable).</summary>
    public string Fsr4Dir => Path.Combine(OperatingSystem.IsWindows() ? PortDir : DataDir, "fsr4_shaders");

    /// <summary>A packaged port: Uncharted.exe (the frozen Python launcher, which runs run.py with --run).</summary>
    public string FrozenLauncher => Path.Combine(PortDir, "Uncharted.exe");
    public bool Frozen => File.Exists(FrozenLauncher);

    /// <summary>A program's file name on this system: "bb-probe" -> bb-probe.exe on Windows, bb-probe elsewhere.</summary>
    public static string Exe(string name) => OperatingSystem.IsWindows() ? name + ".exe" : name;
    /// <summary>The Python the scripts run with when there is no frozen launcher (UNCHARTED_PYTHON overrides).</summary>
    public string Python => GetEnv("UNCHARTED_PYTHON") is { Length: > 0 } py ? py : OperatingSystem.IsWindows() ? "python" : "python3";
}
