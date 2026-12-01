// SPDX-License-Identifier: GPL-3.0-or-later
// From the Triforce launcher (git.triforceproject.com/triforce/source, launcher/App/Host/LinuxHost.cs, GPL-3.0-or-later),
// adapted for the Uncharted launcher; our changes are marked (Uncharted).
using System.Runtime.InteropServices;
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
            .RegisterWebMessageReceivedHandler((_, m) => OnMessage(m))
            .RegisterWindowCreatedHandler((_, _) => DarkBackground());
        var icon = Path.Combine(AppContext.BaseDirectory, "uncharted.png");
        if (File.Exists(icon)) win.SetIconFile(icon);
    }

    // ---------------- (Uncharted) no white flash at the start ----------------
    // WebKitGTK paints a new view white until the page's first frame; the launcher's ground is #0f0d0a (app.css --bg).
    // The view (and the window behind it) gets that colour when GTK adds it to the window, before it ever paints:
    // the window's "add" signal, followed down any container Photino puts between them.
    [StructLayout(LayoutKind.Sequential)] struct GdkRGBA { public double r, g, b, a; }
    static GdkRGBA Ground = new() { r = 0x0f / 255.0, g = 0x0d / 255.0, b = 0x0a / 255.0, a = 1 };
    delegate void AddedFn(IntPtr container, IntPtr widget, IntPtr data);
    static readonly AddedFn added = (_, w, _) => Paint(w);   // (kept alive: GTK holds the pointer)
    [DllImport("libgobject-2.0.so.0")] static extern IntPtr g_type_name_from_instance(IntPtr instance);
    [DllImport("libgobject-2.0.so.0")] static extern ulong g_signal_connect_data(IntPtr instance, string signal, AddedFn handler, IntPtr data, IntPtr destroy, int flags);
    [DllImport("libgobject-2.0.so.0")] static extern bool g_type_check_instance_is_a(IntPtr instance, IntPtr type);
    [DllImport("libgtk-3.so.0")] static extern IntPtr gtk_container_get_type();
    [DllImport("libgtk-3.so.0")] static extern IntPtr gtk_container_get_children(IntPtr container);
    [DllImport("libgtk-3.so.0")] static extern IntPtr gtk_window_list_toplevels();
    [DllImport("libglib-2.0.so.0")] static extern void g_list_free(IntPtr list);
    [DllImport("libgtk-3.so.0")] static extern void gtk_widget_override_background_color(IntPtr widget, int state, ref GdkRGBA color);
    [DllImport("libwebkit2gtk-4.1.so.0")] static extern void webkit_web_view_set_background_color(IntPtr view, ref GdkRGBA color);

    void DarkBackground()
    {
        // (Photino's WindowHandle is Windows only: GTK's own list of the process's windows, the launcher's one)
        try
        {
            var list = gtk_window_list_toplevels();
            var n = 0;
            for (var l = list; l != IntPtr.Zero; l = Marshal.ReadIntPtr(l, IntPtr.Size)) { Paint(Marshal.ReadIntPtr(l)); n++; }
            g_list_free(list);
            if (n == 0) Log.Write("window: no dark ground (no GTK window yet)");
        }
        catch (Exception e) { Log.Write($"window: no dark ground ({e.Message})"); }
    }

    static void Paint(IntPtr widget)
    {
        if (widget == IntPtr.Zero) return;
        var type = Marshal.PtrToStringAnsi(g_type_name_from_instance(widget)) ?? "";
        if (type == "WebKitWebView") { webkit_web_view_set_background_color(widget, ref Ground); Log.Write("window: dark ground on the view"); return; }
        gtk_widget_override_background_color(widget, 0, ref Ground);
        if (!g_type_check_instance_is_a(widget, gtk_container_get_type())) return;
        g_signal_connect_data(widget, "add", added, IntPtr.Zero, IntPtr.Zero, 0);
        var list = gtk_container_get_children(widget);
        for (var l = list; l != IntPtr.Zero; l = Marshal.ReadIntPtr(l, IntPtr.Size)) Paint(Marshal.ReadIntPtr(l));
        g_list_free(list);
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
