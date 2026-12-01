// SPDX-License-Identifier: GPL-3.0-or-later
// The start follows the Triforce launcher's Program.cs (GPL-3.0-or-later); the roles are the Uncharted launcher's.
using System.Text.Json.Nodes;
using Uncharted.Launcher.Host;
using Uncharted.Logic;

namespace Uncharted.Launcher;

static class Program
{
    /// <summary>Roles (as the Python launcher's Uncharted.exe):
    ///   (none)                 the window
    ///   --play [u1|u2|u3]      the game with the saved settings, no window (shortcuts, Steam, front ends)
    ///   --print-env FILE [--start uN] [--collection] [--prepare] [--vram MIB]
    ///                          testing: the environment, input.ini and log header Play would use, as JSON
    /// Exit 3: no WebView2 on this PC (or it could not start).
    /// One window per installation: a second start brings the first one forward. While a version change or an update
    /// runs (Logic/Instances "switch") no window opens and no game starts.</summary>
    [STAThread]
    static int Main(string[] args)
    {
        // The launcher's own data (log, web view, caches): <user dir>\launcher in the installation (Logic/LauncherData).
        // The log starts in the default user folder's; a user_dir set elsewhere (peeked from the settings file) moves
        // it there once, before anything else is made.
        var paths = new Paths();
        var test = Environment.GetEnvironmentVariable("UNCHARTED_TEST_ROOT");
        string dataDir, why;
        if (!string.IsNullOrEmpty(test)) { dataDir = Path.Combine(Path.GetFullPath(test), "launcher"); why = "UNCHARTED_TEST_ROOT"; Directory.CreateDirectory(dataDir); }
        else (dataDir, why) = LauncherData.Choose("", paths.UserDir, LauncherData.Fallback());
        Log.FilePath = Path.Combine(dataDir, "launcher.log");
        Log.Write("start " + string.Join(' ', args));
        if (string.IsNullOrEmpty(test) && LauncherData.PeekUserDir(paths.ConfigFile) is { Length: > 0 } userDir)
        {
            var (other, otherWhy) = LauncherData.Choose(userDir, paths.UserDir, LauncherData.Fallback());
            if (!string.Equals(Path.GetFullPath(other), Path.GetFullPath(dataDir), StringComparison.OrdinalIgnoreCase))
            {
                Log.Write("launcher data: the saves folder is elsewhere (user_dir): moving to " + other);
                (dataDir, why) = (other, otherWhy);
                Log.FilePath = Path.Combine(dataDir, "launcher.log");
            }
        }
        Log.Write($"launcher data: {dataDir} ({why})");

        if (args.Length >= 2 && args[0] == "--print-env") return PrintEnv(paths, args);
        if (args.Length == 5 && args[0] == "--switch-version")
        {
            // The switch role, from the window that started this (it holds the role until it is gone, so there is no
            // moment without it): nothing else touches the installation until the files are in place. Let go just
            // before the launcher in the target starts.
            var lease = Instances.Join("switch", args[1]);
            var parent = int.TryParse(args[4], out var pid) ? pid : 0;
            Instances.SignalReady("switch", args[1], parent);
            return Versions.SwitchVersion(args[1], args[2], args[3], parent,
                t => Headless.Message(t), t => { lease.Dispose(); StartInstalled(t); }, WaitForProcess);
        }
        var installation = Instances.Installation(paths.PortDir);
        const string busy = "A version change or an update of the port is in progress. The launcher opens by itself when it is done.";
        if (args.Contains("--play"))
        {
            if (Instances.Held("switch", installation)) { Log.Write("--play: a switch is in progress"); Headless.Message(busy); return 1; }
            return Headless.Play(paths, args);
        }
        // --repair [FOLDER]: undo a version change that stopped halfway (the window does it at its start, too)
        if (args.Length >= 1 && args[0] == "--repair")
        {
            var folder = args.Length > 1 ? Path.GetFullPath(args[1]) : installation;
            if (Instances.Held("switch", folder)) { Console.Out.WriteLine(busy); return 1; }
            var msg = Versions.RepairInterrupted(folder);
            Console.Out.WriteLine(msg ?? "nothing to repair");
            return msg == null || !msg.Contains("could not") ? 0 : 1;
        }

        // Started by Uncharted.exe's hand-over (UNCHARTED_HANDOVER_PID): it waits until this window is up, and opens
        // its own window when this one exits 3 (no WebView2).
        var handover = int.TryParse(Environment.GetEnvironmentVariable("UNCHARTED_HANDOVER_PID"), out var hp) ? hp : 0;
        Environment.SetEnvironmentVariable("UNCHARTED_HANDOVER_PID", null);   // (not for the game, the switcher)
        var windowLease = Instances.Claim("window", installation);
        if (windowLease == null)
        {
            Log.Write("another launcher window is open on this installation: brought forward");
#if WINDOWS
            WinHost.ActivateExisting(installation);
#endif
            return 0;
        }
        if (Instances.Held("switch", installation)) { Log.Write("a switch or update is in progress: no window"); Headless.Message(busy, false); return 0; }

        var dev = args.Contains("--devtools") || Environment.GetEnvironmentVariable("UNCHARTED_DEVTOOLS") == "1";
        var content = new Content();
        IHost host;
#if WINDOWS
        if (WinHost.RuntimeVersion() == null)
        {
            Log.Write("no WebView2 runtime");
            // (handed over: Uncharted.exe opens its own window on exit 3)
            if (handover == 0)
                Headless.Message("The Uncharted launcher needs Microsoft Edge WebView2, which is not on this PC. " +
                                 "Install it from microsoft.com/edge/webview2 (Evergreen runtime), or start Uncharted.exe --python-launcher.");
            return 3;
        }
        host = new WinHost(content, Path.Combine(dataDir, "webview"), dev)
        {
            FallbackDataDir = Path.Combine(LauncherData.Fallback(), "webview"), HandedOver = handover != 0,
            WindowUp = handover != 0 ? () => Instances.SignalReady("window", installation, handover) : null,
        };
#else
        // The page is dark; GTK draws the open dropdown lists (and the file chooser) in its theme: the dark variant,
        // unless the player set a GTK theme of their own. Before GTK starts.
        // (libc's setenv: .NET's SetEnvironmentVariable changes only its own copy, which GTK does not read)
        if (string.IsNullOrEmpty(Environment.GetEnvironmentVariable("GTK_THEME"))) NativeSetenv("GTK_THEME", "Adwaita:dark", 1);
        foreach (var lib in new[] { "libgtk-3.so.0", "libwebkit2gtk-4.1.so.0" })
            if (!System.Runtime.InteropServices.NativeLibrary.TryLoad(lib, out _))
            {
                Log.Write("missing " + lib);
                Console.Error.WriteLine("The Uncharted launcher needs " + lib + " (GTK 3 and WebKitGTK 4.1).");
                return 4;
            }
        host = new LinuxHost(content, Path.Combine(dataDir, "webview"), dev);
#endif
        Log.Write($"port {paths.PortDir} (packaged: {paths.Frozen}), settings {paths.ConfigFile}");
        var app = new Backend(host, content, paths, dataDir);
#if WINDOWS
        if (host is WinHost wh) { wh.LoadPlace = app.LoadPlace; wh.SavePlace = app.SavePlace; wh.DevicesChanged = app.DevicesChanged; }
#else
        if (host is LinuxHost lh) lh.DevicesChanged = app.DevicesChanged;   // (/dev/input: a controller came or went)
#endif
        Log.Write("backend ready; opening the window");
        host.Message += app.OnMessage;
        host.Run();
        windowLease.Dispose();   // (the window is gone; a game still running keeps this process a while)
        app.Shutdown();
        Log.Write("end");
        return 0;
    }

    /// <summary>The switcher's last step: the launcher of the release now in target (this one when it has it, else the
    /// Python launcher an older release has).</summary>
    static void StartInstalled(string target)
    {
        var cs = Path.Combine(target, "UnchartedLauncher.exe");
        var exe = File.Exists(cs) ? cs : Path.Combine(target, "Uncharted.exe");
        System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo(exe) { WorkingDirectory = target, UseShellExecute = false });
    }

    static void WaitForProcess(int pid)
    {
        try { using var p = System.Diagnostics.Process.GetProcessById(pid); p.WaitForExit(60000); } catch { }
    }

    static int PrintEnv(Paths paths, string[] args)
    {
        string? Arg(string name) { var i = Array.IndexOf(args, name); return i >= 0 && i + 1 < args.Length ? args[i + 1] : null; }
        var ls = LauncherSettings.Load(paths);
        var s = ls.S;
        if (Arg("--start") is { Length: > 0 } st) s["start"] = st;
        int vram = int.TryParse(Arg("--vram"), out var v) ? v : 0;
        var env = GameEnv.Build(paths, s, null, vram);
        if (args.Contains("--collection")) env.Remove("BB_SKIP_COLLECTION_MENU");
        if (args.Contains("--prepare"))
        {
            env["BB_PREPARE_ONLY"] = "1";
            if (Shaders.List(paths, GameFiles.Str(s, "start")) is { } lists) env.TryAdd("BB_VARIANT_SHIP", lists.Ship);
        }
        string ini = "";
        // (read as the Python test side reads it: text mode, newlines as "\n")
        try { ini = File.ReadAllText(paths.InputIniPath).Replace("\r\n", "\n"); } catch { }
        var o = new JsonObject
        {
            ["env"] = new JsonObject(env.Select(kv => KeyValuePair.Create(kv.Key, (JsonNode?)kv.Value))),
            ["input_ini"] = ini,
            ["log_header"] = GameEnv.LogHeader(paths, s, Headless.PortVersion(paths)),
        };
        File.WriteAllText(args[1], o.ToJsonString());
        return 0;
    }

    [System.Runtime.InteropServices.DllImport("libc", EntryPoint = "setenv")]
    static extern int NativeSetenv(string name, string value, int overwrite);
}
