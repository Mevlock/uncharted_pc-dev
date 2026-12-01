// SPDX-License-Identifier: GPL-3.0-or-later
// From the Triforce launcher (git.triforceproject.com/triforce/source, launcher/App/Host/LinuxHost.cs, GPL-3.0-or-later),
// adapted for the Uncharted launcher; our changes are marked (Uncharted).
using System.Text;
using System.Text.RegularExpressions;
using Photino.NET;
using Uncharted.Logic;

namespace Uncharted.Launcher.Host;

/// <summary>Linux: Photino (WebKitGTK) in a window the desktop frames (on a Steam Deck in Game Mode, gamescope shows it full
/// screen). The page opens at app://localhost/ui/index.html, so it and everything it loads come through the app:// scheme
/// on one origin.
/// Dropped files: WebKitGTK puts file:// links in the drop's text/uri-list, so the page sends them in the JSON.</summary>
public sealed class LinuxHost : IHost
{
    public string Origin => "app://localhost/";
    public bool CustomChrome => false;
    public event Action<string, string[]>? Message;

    readonly Content content;
    readonly PhotinoWindow win;
    readonly List<string> early = new();
    bool pageReady;
    FileSystemWatcher? devices;

    /// <summary>(Uncharted) A controller arrived or left: as WinHost's WM_DEVICECHANGE, from /dev/input (udev adds and
    /// removes the event / js nodes of every input device; the backend probes again after 500 ms of quiet).</summary>
    public Action? DevicesChanged;

    public LinuxHost(Content content, string dataDir, bool devTools)
    {
        this.content = content;
        win = new PhotinoWindow()
            .SetTitle("Uncharted")
            .SetUseOsDefaultSize(false).SetSize(1280, 800).SetMinSize(1024, 640).Center()
            .SetResizable(true)
            .SetDevToolsEnabled(devTools).SetContextMenuEnabled(devTools)
            .SetGrantBrowserPermissions(true)
            .SetTemporaryFilesPath(dataDir)
            .RegisterCustomSchemeHandler("app", Serve)
            .RegisterWebMessageReceivedHandler((_, m) => OnMessage(m));
        var icon = Path.Combine(AppContext.BaseDirectory, "uncharted.png");
        if (File.Exists(icon)) win.SetIconFile(icon);
    }

    Stream Serve(object sender, string scheme, string url, out string contentType)
    {
        var path = url.Substring(url.IndexOf("://", StringComparison.Ordinal) + 3);
        path = path.Substring(path.IndexOf('/') is var i and >= 0 ? i : path.Length);
        var got = content.Get(path);
        if (got is { } g) { contentType = g.mime; return new MemoryStream(g.data); }
        contentType = "text/plain";
        return new MemoryStream(Array.Empty<byte>());
    }

    void OnMessage(string json)
    {
        var files = new List<string>();
        foreach (Match m in Regex.Matches(json, "\"file://([^\"]+)\""))
            files.Add(Uri.UnescapeDataString(m.Groups[1].Value));
        if (json.Contains("\"t\":\"ready\"")) { pageReady = true; foreach (var p in early) win.SendWebMessage(p); early.Clear(); }
        Message?.Invoke(json, files.ToArray());
    }

    public void Run()
    {
        // From the app scheme itself, as on Windows: a raw string would be about:blank with a null origin, so every fetch of
        // the page's own files (the music, read for Web Audio) would be cross-origin and fail in WebKitGTK.
        win.Load(new Uri(Origin + "ui/index.html" + Environment.GetEnvironmentVariable("UNCHARTED_START")));
        WatchDevices();
        win.WaitForClose();
        devices?.Dispose();
    }

    // (Uncharted) inotify on /dev/input: only the event* and js* nodes (the by-id / by-path links follow them).
    void WatchDevices()
    {
        try
        {
            devices = new FileSystemWatcher("/dev/input") { IncludeSubdirectories = false, NotifyFilter = NotifyFilters.FileName };
            FileSystemEventHandler changed = (_, e) =>
            {
                if (!(e.Name?.StartsWith("event") == true || e.Name?.StartsWith("js") == true)) return;
                Log.Write($"devices: {(e.ChangeType == WatcherChangeTypes.Created ? "arrived" : "removed")} ({e.Name})");
                DevicesChanged?.Invoke();
            };
            devices.Created += changed;
            devices.Deleted += changed;
            devices.EnableRaisingEvents = true;
        }
        catch (Exception e) { Log.Write($"devices: no /dev/input watch ({e.Message})"); }
    }

    public void Post(string json) => Invoke(() =>
    {
        if (!pageReady) { early.Add(json); return; }
        win.SendWebMessage(json);
    });

    public void Invoke(Action a) => win.Invoke(a);
    public void Minimize() => Invoke(() => win.SetMinimized(true));
    public void ToggleMaximize() => Invoke(() => win.SetMaximized(!win.Maximized));
    public void Close() => Invoke(() => win.Close());
    public void Attention(string title, string text) => Invoke(() => { try { win.SendNotification(title, text); } catch { } });
    public void Activate() => Invoke(() => win.SetMinimized(false));

    public string? PickFile(string title, string filterName, string pattern)
    {
        var r = win.ShowOpenFile(title, null, false, new (string, string[])[] { (filterName, new[] { pattern }), ("All files", new[] { "*" }) });
        return r is { Length: > 0 } ? r[0] : null;
    }

    public string? PickFolder(string title)
    {
        var r = win.ShowOpenFolder(title, null, false);
        return r is { Length: > 0 } ? r[0] : null;
    }
}
