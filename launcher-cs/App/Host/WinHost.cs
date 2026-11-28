// SPDX-License-Identifier: GPL-3.0-or-later
// From the Triforce launcher (git.triforceproject.com/triforce/source, launcher/App/Host/WinHost.cs, GPL-3.0-or-later),
// adapted for the Uncharted launcher; our changes are marked (Uncharted).
using System.Collections.Concurrent;
using System.Runtime.InteropServices;
using Microsoft.Web.WebView2.Core;
using Uncharted.Logic;

namespace Uncharted.Launcher.Host;

/// <summary>Windows: a plain Win32 window with no frame of its own (the page draws the bar and the three window buttons),
/// WebView2 filling it. The page is served from https://app.uncharted/ by WebResourceRequested (a real secure origin, so
/// the page behaves exactly as in a browser). Dropped files arrive with their full paths
/// (chrome.webview.postMessageWithAdditionalObjects), which a page alone can never see.</summary>
public sealed class WinHost : IHost
{
    public const string Host = "app.uncharted";
    public string Origin => "https://" + Host + "/";
    public bool CustomChrome => true;
    public event Action<string, string[]>? Message;

    readonly Content content;
    readonly string dataDir;
    readonly bool devTools;
    readonly int width, height;
    IntPtr hwnd;
    WndProc? proc;   // kept alive: the window calls it
    CoreWebView2Environment? env;
    CoreWebView2Controller? ctl;
    CoreWebView2? web;
    readonly ConcurrentQueue<Action> queue = new();
    readonly List<string> early = new();   // messages posted before the page could take them
    bool pageReady;

    public WinHost(Content content, string dataDir, bool devTools, int width = 1280, int height = 800)
    {
        this.content = content; this.dataDir = dataDir; this.devTools = devTools; this.width = width; this.height = height;
    }

    /// <summary>(Uncharted) The web view's folder when the one beside the saves does not work (a network share, a FAT
    /// stick): the per-user one. Null: none.</summary>
    public string? FallbackDataDir { get; init; }
    /// <summary>(Uncharted) Started by the Python launcher's hand-over: a web view that cannot start exits 3 without a
    /// message, so that launcher opens its own window instead.</summary>
    public bool HandedOver { get; init; }
    /// <summary>(Uncharted) Called once the web view is made (the window will show).</summary>
    public Action? WindowUp { get; set; }

    /// <summary>(Uncharted) The open launcher window of this installation brought forward (a second start). False when
    /// none was found.</summary>
    public static bool ActivateExisting(string installation)
    {
        IntPtr found = IntPtr.Zero, any = IntPtr.Zero;
        var root = Path.GetFullPath(installation).TrimEnd('\\') + "\\";
        EnumWindows((h, _) =>
        {
            var cls = new System.Text.StringBuilder(64);
            if (GetClassName(h, cls, cls.Capacity) == 0 || cls.ToString() != "UnchartedLauncher") return true;
            if (any == IntPtr.Zero) any = h;
            GetWindowThreadProcessId(h, out var pid);
            try
            {
                using var p = System.Diagnostics.Process.GetProcessById((int)pid);
                var exe = p.MainModule?.FileName;
                if (exe != null && Path.GetFullPath(exe).StartsWith(root, StringComparison.OrdinalIgnoreCase)) { found = h; return false; }
            }
            catch (Exception) { }
            return true;
        }, IntPtr.Zero);
        var w = found != IntPtr.Zero ? found : any;
        if (w == IntPtr.Zero) return false;
        if (IsIconic(w)) ShowWindow(w, 9);
        SetForegroundWindow(w);
        return true;
    }
    delegate bool EnumProc(IntPtr h, IntPtr l);
    [DllImport("user32")] static extern bool EnumWindows(EnumProc f, IntPtr l);
    [DllImport("user32", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr h, System.Text.StringBuilder s, int n);
    [DllImport("user32")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);

    /// <summary>Is the WebView2 runtime on this PC? (Windows 11 always; Windows 10 nearly always via Edge.) The old Setup
    /// rolls back when the new exe exits nonzero fast, so the caller checks this first and exits 3 when it is missing.</summary>
    public static string? RuntimeVersion()
    {
        try { return CoreWebView2Environment.GetAvailableBrowserVersionString(); } catch { return null; }
    }

    public void Run()
    {
        SetProcessDpiAwarenessContext(new IntPtr(-4));   // per monitor v2 (the manifest says so too)
        var hinst = GetModuleHandle(null);
        proc = WindowProc;
        var wc = new WNDCLASSEX
        {
            cbSize = Marshal.SizeOf<WNDCLASSEX>(), style = 0x0003, lpfnWndProc = proc, hInstance = hinst,
            hCursor = LoadCursor(IntPtr.Zero, 32512), hbrBackground = CreateSolidBrush(0x000a0d0f), lpszClassName = "UnchartedLauncher",
            hIcon = LoadIcon(hinst, new IntPtr(32512)), hIconSm = LoadIcon(hinst, new IntPtr(32512)),
        };
        RegisterClassEx(ref wc);

        // (Uncharted) Where and how big: the remembered place when the window fits wholly in a connected monitor's work
        // area there (matched by bounds, not by display names), else centred on the primary monitor; 1280 x 800 at that
        // monitor's own scale, never more than 92 % of its work area. Set while the window is still hidden: no jump.
        var monitors = Monitors();
        var (place, remembered) = WindowPlace.Choose(LoadPlace?.Invoke(), monitors, width, height);
        int x = place.L, y = place.T, w = place.W, h = place.H;
        Log.Write($"window: {(remembered ? "remembered place" : "centred on the primary monitor")} {x},{y} {w}x{h}; monitors: " +
                  string.Join("; ", monitors.Select(mo => $"{mo.Bounds.L},{mo.Bounds.T} {mo.Bounds.W}x{mo.Bounds.H} {mo.Dpi} dpi{(mo.Primary ? " primary" : "")}")));
        // (Uncharted) overlapped window minus the sizing border and the maximize box: one fixed size, never a jump to
        // another one (the page draws its own – and ✕).
        const uint style = 0x00CF0000 & ~0x00040000u & ~0x00010000u;
        hwnd = CreateWindowEx(0, "UnchartedLauncher", "Uncharted", style, x, y, w, h, IntPtr.Zero, IntPtr.Zero, hinst, IntPtr.Zero);
        var m = new MARGINS { cyBottomHeight = 1 };
        DwmExtendFrameIntoClientArea(hwnd, ref m);          // keeps Windows' own shadow and rounded corners
        int dark = 1; DwmSetWindowAttribute(hwnd, 20, ref dark, 4);
        RegisterDevices();
        SetWindowPos(hwnd, IntPtr.Zero, 0, 0, 0, 0, 0x0027);  // frame changed: our WM_NCCALCSIZE takes effect

        SynchronizationContext.SetSynchronizationContext(new Ctx(this));
        _ = StartWebView();
        // (Uncharted) The window shows once the page has drawn its first frame (the page's "ready"), at its final size
        // and place: never an empty frame first, never a small window that then grows. A page that never says ready
        // still shows after 5 s.
        _ = Task.Delay(5000).ContinueWith(_ => Invoke(ShowOnce));

        while (GetMessage(out var msg, IntPtr.Zero, 0, 0) > 0)
        {
            TranslateMessage(ref msg);
            DispatchMessage(ref msg);
        }
        try { ctl?.Close(); } catch { }
    }

    async Task StartWebView()
    {
        try
        {
            // (Uncharted) a screenshot run draws off-screen: Chromium must not stop drawing a window it thinks is hidden
            var hidden = Environment.GetEnvironmentVariable("UNCHARTED_SHOT") is { Length: > 0 } ? ",CalculateNativeWinOcclusion --disable-renderer-backgrounding --disable-backgrounding-occluded-windows" : "";
            var opt = new CoreWebView2EnvironmentOptions("--autoplay-policy=no-user-gesture-required --disable-features=msSmartScreenProtection" + hidden);
            // (Uncharted) the folder beside the saves first; when the web view cannot start there (a network share, a
            // FAT stick, a folder it may not lock), the per-user folder
            var dirs = new List<string> { dataDir };
            if (FallbackDataDir is { Length: > 0 } fb && !string.Equals(Path.GetFullPath(fb), Path.GetFullPath(dataDir), StringComparison.OrdinalIgnoreCase)) dirs.Add(fb);
            for (int i = 0; ; i++)
            {
                try
                {
                    Log.Write("webview: creating the environment in " + dirs[i]);
                    Directory.CreateDirectory(dirs[i]);
                    env = await CoreWebView2Environment.CreateAsync(null, dirs[i], opt);
                    Log.Write("webview: environment " + env.BrowserVersionString);
                    ctl = await env.CreateCoreWebView2ControllerAsync(hwnd);
                    break;
                }
                catch (Exception e) when (i + 1 < dirs.Count)
                {
                    Log.Write($"webview: could not start in {dirs[i]} ({e.Message}): trying {dirs[i + 1]}");
                    env = null;
                }
            }
            Log.Write("webview: controller made");
            try { WindowUp?.Invoke(); } catch (Exception e) { Log.Write("window up: " + e.Message); }
            ctl.DefaultBackgroundColor = System.Drawing.Color.FromArgb(255, 15, 13, 10);
            Resize();
            web = ctl.CoreWebView2;
            if (Environment.GetEnvironmentVariable("UNCHARTED_SHOT") is { Length: > 0 }) web.IsMuted = true;   // (Uncharted) test runs make no sound
            var s = web.Settings;
            s.AreDevToolsEnabled = devTools;
            s.AreDefaultContextMenusEnabled = devTools;
            s.AreBrowserAcceleratorKeysEnabled = devTools;
            s.IsZoomControlEnabled = false;
            s.IsStatusBarEnabled = false;
            s.IsPinchZoomEnabled = false;
            s.IsSwipeNavigationEnabled = false;
            s.IsPasswordAutosaveEnabled = false;
            s.IsGeneralAutofillEnabled = false;
            s.IsNonClientRegionSupportEnabled = true;   // CSS app-region: drag = our title bar (move, snap, double-click)
            web.AddWebResourceRequestedFilter("https://" + Host + "/*", CoreWebView2WebResourceContext.All);
            web.WebResourceRequested += OnRequest;
            web.WebMessageReceived += OnMessage;
            web.NewWindowRequested += (_, e) => { e.Handled = true; OpenUrl(e.Uri); };
            web.NavigationStarting += (_, e) =>
            {
                // Only our own page lives in this window; a link elsewhere opens in the player's browser.
                if (!e.Uri.StartsWith(Origin, StringComparison.OrdinalIgnoreCase)) { e.Cancel = true; OpenUrl(e.Uri); }
            };
            // (Uncharted) no frame of another site either (the page has none)
            web.FrameNavigationStarting += (_, e) => { if (!e.Uri.StartsWith(Origin, StringComparison.OrdinalIgnoreCase)) e.Cancel = true; };
            web.ProcessFailed += (_, e) => Log.Write("webview process failed: " + e.ProcessFailedKind);
            web.NavigationCompleted += (_, e) => Log.Write($"webview: page loaded (ok {e.IsSuccess}, {e.WebErrorStatus})");
            Log.Write("webview: navigating");
            web.Navigate(Origin + "ui/index.html" + Environment.GetEnvironmentVariable("UNCHARTED_START"));
            ctl.MoveFocus(CoreWebView2MoveFocusReason.Programmatic);
        }
        catch (Exception e)
        {
            Log.Write("webview: " + e);
            // (handed over by Uncharted.exe: it opens its own window on exit 3, so no message here)
            if (!HandedOver) MessageBox(hwnd, "The Uncharted launcher could not open its window (Microsoft Edge WebView2 failed to start).\n\n" + e.Message, "Uncharted", 0x10);
            Environment.Exit(3);
        }
    }

    bool servedAny;
    void OnRequest(object? sender, CoreWebView2WebResourceRequestedEventArgs e)
    {
        var path = new Uri(e.Request.Uri).AbsolutePath;
        var got = content.Get(path);
        if (!servedAny || got == null) Log.Write($"webview: served {path} ({(got == null ? "404" : got.Value.data.Length + " bytes")})");
        servedAny = true;
        // (Uncharted) the page's scripts and styles only from here (no script of anyone else, no inline script), and no
        // other site may read what is served (no Access-Control-Allow-Origin)
        e.Response = got is { } g
            ? env!.CreateWebResourceResponse(new MemoryStream(g.data), 200, "OK", "Content-Type: " + g.mime + "\r\nCache-Control: no-store\r\n" +
                  "Content-Security-Policy: default-src 'self'; img-src 'self' data:; style-src 'self' 'unsafe-inline'; object-src 'none'; frame-src 'none'; base-uri 'none'")
            : env!.CreateWebResourceResponse(null, 404, "Not Found", "Cache-Control: no-store");
    }

    void OnMessage(object? sender, CoreWebView2WebMessageReceivedEventArgs e)
    {
        // (Uncharted) only our own page speaks to the launcher
        if (!e.Source.StartsWith(Origin, StringComparison.OrdinalIgnoreCase)) { Log.Write("webview: a message from " + e.Source + " ignored"); return; }
        string json;
        try { json = e.TryGetWebMessageAsString(); } catch { json = e.WebMessageAsJson; }
        var files = new List<string>();
        try
        {
            if (e.AdditionalObjects != null)
                foreach (var o in e.AdditionalObjects) if (o is CoreWebView2File f) files.Add(f.Path);
        }
        catch { }
        if (json.Contains("\"t\":\"ready\""))
        {
            pageReady = true; foreach (var p in early) web!.PostWebMessageAsString(p); early.Clear();
            ShowOnce();
            if (Environment.GetEnvironmentVariable("UNCHARTED_SHOT") is { Length: > 0 } shot) _ = Shot(shot);
        }
        Message?.Invoke(json, files.ToArray());
    }

    /// <summary>Testing: UNCHARTED_SHOT="a.png@3000;b.png@9000" saves the page as drawn at those times (ms after the page is up),
    /// then closes the window (a single "a.png" uses UNCHARTED_SHOT_DELAY, default 2500). UNCHARTED_SHOT_JS runs in the page first.
    /// Lets a change be checked without anyone looking at the screen.</summary>
    async Task Shot(string spec)
    {
        try
        {
            if (Environment.GetEnvironmentVariable("UNCHARTED_SHOT_JS") is { Length: > 0 } js) await web!.ExecuteScriptAsync(js);
            var t0 = DateTime.UtcNow;
            var def = int.TryParse(Environment.GetEnvironmentVariable("UNCHARTED_SHOT_DELAY"), out var d) ? d : 2500;
            foreach (var part in spec.Split(';', StringSplitOptions.RemoveEmptyEntries))
            {
                var at = part.LastIndexOf('@');
                var (file, ms) = at > 2 && int.TryParse(part[(at + 1)..], out var m) ? (part[..at], m) : (part, def);
                var wait = TimeSpan.FromMilliseconds(ms) - (DateTime.UtcNow - t0);
                if (wait > TimeSpan.Zero) await Task.Delay(wait);
                using (var f = File.Create(file)) await web!.CapturePreviewAsync(CoreWebView2CapturePreviewImageFormat.Png, f);
                Log.Write("shot " + file);
            }
        }
        catch (Exception e) { Log.Write("shot: " + e.Message); }
        Close();
    }

    public void Post(string json) => Invoke(() =>
    {
        if (web == null || !pageReady) { early.Add(json); return; }
        web.PostWebMessageAsString(json);
    });

    public void Invoke(Action a)
    {
        queue.Enqueue(a);
        PostMessage(hwnd, WM_RUN, IntPtr.Zero, IntPtr.Zero);
    }

    // ---------------- (Uncharted) the window's place, monitors, device changes ----------------
    public Func<WindowPlace.Saved?>? LoadPlace;
    public Action<WindowPlace.Saved, bool>? SavePlace;
    public Action? DevicesChanged;
    static readonly IntPtr PlaceTimer = new(0x55C1);

    void KeepPlace(bool now)
    {
        if (IsIconic(hwnd) || !GetWindowRect(hwnd, out var r)) return;
        var mon = MonitorFromWindow(hwnd, 2);
        var mi = new MONITORINFO { cbSize = Marshal.SizeOf<MONITORINFO>() };
        if (!GetMonitorInfo(mon, ref mi)) return;
        var place = new WindowPlace.Saved(r.left, r.top, new WindowPlace.Rect(mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right, mi.rcMonitor.bottom), (int)GetDpiForWindow(hwnd));
        try { SavePlace?.Invoke(place, now); } catch (Exception e) { Log.Write("window place: " + e.Message); }
    }

    static List<WindowPlace.Monitor> Monitors()
    {
        var list = new List<WindowPlace.Monitor>();
        EnumDisplayMonitors(IntPtr.Zero, IntPtr.Zero, (hm, _, _, _) =>
        {
            var mi = new MONITORINFO { cbSize = Marshal.SizeOf<MONITORINFO>() };
            if (GetMonitorInfo(hm, ref mi))
            {
                uint dx = 96, dy = 96;
                try { GetDpiForMonitor(hm, 0, out dx, out dy); } catch { }
                list.Add(new WindowPlace.Monitor(new WindowPlace.Rect(mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right, mi.rcMonitor.bottom),
                                                 new WindowPlace.Rect(mi.rcWork.left, mi.rcWork.top, mi.rcWork.right, mi.rcWork.bottom), (int)dx, (mi.dwFlags & 1) != 0));
            }
            return true;
        }, IntPtr.Zero);
        return list;
    }

    void RegisterDevices()
    {
        // HID (DualSense, DualShock, most pads) and the XInput class (Xbox pads)
        foreach (var g in new[] { new Guid("4D1E55B2-F16F-11CF-88CB-001111000030"), new Guid("EC87F1E3-C13B-4100-B5F7-8B84D54260CB") })
        {
            var f = new DEV_BROADCAST_DEVICEINTERFACE { dbcc_size = Marshal.SizeOf<DEV_BROADCAST_DEVICEINTERFACE>(), dbcc_devicetype = 5, dbcc_classguid = g };
            if (RegisterDeviceNotification(hwnd, ref f, 0) == IntPtr.Zero) Log.Write("devices: could not watch " + g);
        }
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct DEV_BROADCAST_DEVICEINTERFACE { public int dbcc_size, dbcc_devicetype, dbcc_reserved; public Guid dbcc_classguid; public short dbcc_name; }
    delegate bool MonitorEnumProc(IntPtr hm, IntPtr hdc, IntPtr rect, IntPtr data);
    [DllImport("user32")] static extern bool EnumDisplayMonitors(IntPtr hdc, IntPtr clip, MonitorEnumProc proc, IntPtr data);
    [DllImport("shcore")] static extern int GetDpiForMonitor(IntPtr hm, int type, out uint dx, out uint dy);
    [DllImport("user32")] static extern uint GetDpiForWindow(IntPtr h);
    [DllImport("user32")] static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32")] static extern IntPtr SetTimer(IntPtr h, IntPtr id, uint ms, IntPtr fn);
    [DllImport("user32")] static extern bool KillTimer(IntPtr h, IntPtr id);
    [DllImport("user32", CharSet = CharSet.Unicode)] static extern IntPtr RegisterDeviceNotification(IntPtr h, ref DEV_BROADCAST_DEVICEINTERFACE f, uint flags);

    bool shown;
    void ShowOnce()
    {
        if (shown) return;
        shown = true;
        Log.Write("window: shown" + (pageReady ? " (page ready)" : " (page NOT ready: the 5 s fallback)"));
        if (Environment.GetEnvironmentVariable("UNCHARTED_SHOT") is { Length: > 0 })
        {
            // (Uncharted) a screenshot run (tests): far off the screens and never activated, so it takes nobody's focus
            // On the screen (Chromium stops drawing a window it finds hidden or off every screen, and the capture then
            // waits for a frame that never comes) but invisible: 1/255 opaque, clicks pass through, no taskbar button.
            SetWindowLongPtr(hwnd, -20, (IntPtr)(GetWindowLongPtr(hwnd, -20).ToInt64() | 0x80000 | 0x20 | 0x80));   // WS_EX_LAYERED | TRANSPARENT | TOOLWINDOW
            SetLayeredWindowAttributes(hwnd, 0, 1, 2);   // LWA_ALPHA
            ShowWindow(hwnd, 4);   // SW_SHOWNOACTIVATE
            if (ctl != null) { ctl.IsVisible = true; Resize(); }
            return;
        }
        ShowWindow(hwnd, 5);
        UpdateWindow(hwnd);
        SetForegroundWindow(hwnd);
        // (Uncharted) the controller was made while the window was still hidden (it shows only once the page has drawn):
        // WebView2 keeps such a view hidden and the window stayed black (2026-11-27, the first real start). Shown here
        // with the window, sized again, told where it is.
        if (ctl != null)
        {
            ctl.IsVisible = true;
            Resize();
            ctl.NotifyParentWindowPositionChanged();
            ctl.MoveFocus(CoreWebView2MoveFocusReason.Programmatic);
        }
        Log.Write($"window: webview visible {ctl?.IsVisible}, bounds {ctl?.Bounds}");
    }

    public void Minimize() => Invoke(() => ShowWindow(hwnd, 6));
    public void ToggleMaximize() => Invoke(() => ShowWindow(hwnd, IsZoomed(hwnd) ? 9 : 3));
    public void Close() => Invoke(() => PostMessage(hwnd, 0x0010, IntPtr.Zero, IntPtr.Zero));
    public void Attention(string title, string text) => Invoke(() =>
    {
        if (GetForegroundWindow() == hwnd) return;
        var f = new FLASHWINFO { cbSize = (uint)Marshal.SizeOf<FLASHWINFO>(), hwnd = hwnd, dwFlags = 3 | 12 /* all, until foreground */ };
        FlashWindowEx(ref f);
    });
    [StructLayout(LayoutKind.Sequential)] struct FLASHWINFO { public uint cbSize; public IntPtr hwnd; public uint dwFlags, uCount, dwTimeout; }
    [DllImport("user32")] static extern bool FlashWindowEx(ref FLASHWINFO f);
    [DllImport("user32")] static extern IntPtr GetForegroundWindow();

    public void Activate() => Invoke(() => { if (IsIconic(hwnd)) ShowWindow(hwnd, 9); SetForegroundWindow(hwnd); });

    void Resize()
    {
        if (ctl == null) return;
        GetClientRect(hwnd, out var r);
        ctl.Bounds = new System.Drawing.Rectangle(0, 0, r.right - r.left, r.bottom - r.top);
    }

    const uint WM_RUN = 0x8001;
    IntPtr WindowProc(IntPtr h, uint msg, IntPtr wp, IntPtr lp)
    {
        switch (msg)
        {
            case WM_RUN:
                while (queue.TryDequeue(out var a)) { try { a(); } catch (Exception ex) { Log.Write("ui: " + ex); } }
                return IntPtr.Zero;
            case 0x0083: // WM_NCCALCSIZE: the whole window is client area (the page draws the bar)
                if (wp != IntPtr.Zero)
                {
                    if (IsZoomed(h))
                    {
                        // Maximized windows overhang the screen by the frame; pull the client back inside the monitor.
                        var p = Marshal.PtrToStructure<NCCALCSIZE_PARAMS>(lp);
                        var mon = MonitorFromWindow(h, 2);
                        var mi = new MONITORINFO { cbSize = Marshal.SizeOf<MONITORINFO>() };
                        GetMonitorInfo(mon, ref mi);
                        p.rgrc0 = mi.rcWork;
                        Marshal.StructureToPtr(p, lp, false);
                    }
                    return IntPtr.Zero;
                }
                break;
            case 0x0005: // WM_SIZE
                Resize();
                Post("{\"t\":\"max\",\"on\":" + (IsZoomed(h) ? "true" : "false") + "}");
                return IntPtr.Zero;
            case 0x0003: // WM_MOVE
                ctl?.NotifyParentWindowPositionChanged();
                if (shown) SetTimer(h, PlaceTimer, 600, IntPtr.Zero);   // (Uncharted) the place kept once the window rests
                break;
            case 0x0232: // WM_EXITSIZEMOVE (Uncharted): the end of a drag
                if (shown) KeepPlace(true);
                break;
            case 0x0113: // WM_TIMER
                if (wp == PlaceTimer) { KillTimer(h, PlaceTimer); KeepPlace(true); return IntPtr.Zero; }
                break;
            case 0x0219: // WM_DEVICECHANGE (Uncharted): a HID / XInput device arrived or left
                if (wp.ToInt64() is 0x8000 or 0x8004) { Log.Write($"devices: {(wp.ToInt64() == 0x8000 ? "arrived" : "removed")}"); DevicesChanged?.Invoke(); }
                break;
            case 0x0006: // WM_ACTIVATE: give the page the keyboard back (and so the controller)
                if ((wp.ToInt64() & 0xFFFF) != 0) ctl?.MoveFocus(CoreWebView2MoveFocusReason.Programmatic);
                break;
            case 0x02E0: // WM_DPICHANGED: take the size Windows suggests
                var rc = Marshal.PtrToStructure<RECT>(lp);
                SetWindowPos(h, IntPtr.Zero, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, 0x0014);
                return IntPtr.Zero;
            case 0x0002: // WM_DESTROY
                if (shown) KeepPlace(false);   // (Uncharted) saved with the settings at the end
                PostQuitMessage(0);
                return IntPtr.Zero;
        }
        return DefWindowProc(h, msg, wp, lp);
    }

    static void OpenUrl(string url)
    {
        // (Uncharted) https only: every link the launcher has is one
        if (!Uri.TryCreate(url, UriKind.Absolute, out var u) || u.Scheme != Uri.UriSchemeHttps) return;
        try { System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo(u.AbsoluteUri) { UseShellExecute = true }); } catch { }
    }

    // ---------------- file pickers (the system's own: IFileOpenDialog) ----------------
    public string? PickFile(string title, string filterName, string pattern) => Pick(title, false, filterName, pattern);
    public string? PickFolder(string title) => Pick(title, true, null, null);

    string? Pick(string title, bool folder, string? filterName, string? pattern)
    {
        var dlg = (IFileOpenDialog)new FileOpenDialogRCW();
        try
        {
            dlg.GetOptions(out var o);
            dlg.SetOptions(o | 0x40 /*FORCEFILESYSTEM*/ | (folder ? 0x20u /*PICKFOLDERS*/ : 0) | 0x1000 /*FILEMUSTEXIST*/);
            dlg.SetTitle(title);
            if (!folder && filterName != null)
                dlg.SetFileTypes(2, new[] { new COMDLG_FILTERSPEC { pszName = filterName, pszSpec = pattern! }, new COMDLG_FILTERSPEC { pszName = "All files", pszSpec = "*.*" } });
            if (dlg.Show(hwnd) != 0) return null;
            dlg.GetResult(out var item);
            item.GetDisplayName(0x80058000 /*SIGDN_FILESYSPATH*/, out var path);
            return path;
        }
        catch (Exception e) { Log.Write("picker: " + e.Message); return null; }
        finally { Marshal.ReleaseComObject(dlg); }
    }

    sealed class Ctx(WinHost host) : SynchronizationContext
    {
        public override void Post(SendOrPostCallback d, object? state) => host.Invoke(() => d(state));
        public override void Send(SendOrPostCallback d, object? state) => host.Invoke(() => d(state));
        public override SynchronizationContext CreateCopy() => this;
    }

    // ---------------- Win32 ----------------
    delegate IntPtr WndProc(IntPtr h, uint m, IntPtr w, IntPtr l);
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct WNDCLASSEX
    {
        public int cbSize; public uint style; public WndProc lpfnWndProc; public int cbClsExtra, cbWndExtra; public IntPtr hInstance, hIcon, hCursor, hbrBackground;
        public string? lpszMenuName; public string lpszClassName; public IntPtr hIconSm;
    }
    [StructLayout(LayoutKind.Sequential)] struct RECT { public int left, top, right, bottom; }
    [StructLayout(LayoutKind.Sequential)] struct MSG { public IntPtr hwnd; public uint message; public IntPtr wParam, lParam; public uint time; public int x, y; }
    [StructLayout(LayoutKind.Sequential)] struct MARGINS { public int cxLeftWidth, cxRightWidth, cyTopHeight, cyBottomHeight; }
    [StructLayout(LayoutKind.Sequential)] struct NCCALCSIZE_PARAMS { public RECT rgrc0, rgrc1, rgrc2; public IntPtr lppos; }
    [StructLayout(LayoutKind.Sequential)] struct MONITORINFO { public int cbSize; public RECT rcMonitor, rcWork; public uint dwFlags; }

    [DllImport("user32", CharSet = CharSet.Unicode)] static extern ushort RegisterClassEx(ref WNDCLASSEX c);
    [DllImport("user32", CharSet = CharSet.Unicode)] static extern IntPtr CreateWindowEx(uint ex, string cls, string name, uint style, int x, int y, int w, int h, IntPtr parent, IntPtr menu, IntPtr inst, IntPtr p);
    [DllImport("user32", CharSet = CharSet.Unicode)] static extern IntPtr DefWindowProc(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32", CharSet = CharSet.Unicode)] static extern int GetMessage(out MSG m, IntPtr h, uint a, uint b);
    [DllImport("user32")] static extern bool TranslateMessage(ref MSG m);
    [DllImport("user32", CharSet = CharSet.Unicode)] static extern IntPtr DispatchMessage(ref MSG m);
    [DllImport("user32", CharSet = CharSet.Unicode)] static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32")] static extern void PostQuitMessage(int c);
    [DllImport("user32")] static extern bool ShowWindow(IntPtr h, int c);
    [DllImport("user32")] static extern bool UpdateWindow(IntPtr h);
    [DllImport("user32")] static extern bool IsZoomed(IntPtr h);
    [DllImport("user32")] static extern bool IsIconic(IntPtr h);
    [DllImport("user32")] static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32")] static extern bool GetClientRect(IntPtr h, out RECT r);
    [DllImport("user32")] static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int w, int hh, uint f);
    [DllImport("user32", CharSet = CharSet.Unicode)] static extern IntPtr LoadCursor(IntPtr i, int id);
    [DllImport("user32", CharSet = CharSet.Unicode)] static extern IntPtr LoadIcon(IntPtr i, IntPtr id);
    [DllImport("user32")] static extern uint GetDpiForSystem();
    [DllImport("user32")] static extern int GetSystemMetrics(int index);
    [DllImport("user32", EntryPoint = "GetWindowLongPtrW")] static extern IntPtr GetWindowLongPtr(IntPtr h, int i);
    [DllImport("user32", EntryPoint = "SetWindowLongPtrW")] static extern IntPtr SetWindowLongPtr(IntPtr h, int i, IntPtr v);
    [DllImport("user32")] static extern bool SetLayeredWindowAttributes(IntPtr h, uint key, byte alpha, uint flags);
    [DllImport("user32")] static extern bool SetProcessDpiAwarenessContext(IntPtr v);
    [DllImport("user32")] static extern bool SystemParametersInfo(uint a, uint b, ref RECT r, uint c);
    [DllImport("user32")] static extern IntPtr MonitorFromWindow(IntPtr h, uint f);
    [DllImport("user32")] static extern bool GetMonitorInfo(IntPtr m, ref MONITORINFO i);
    [DllImport("user32", CharSet = CharSet.Unicode)] static extern int MessageBox(IntPtr h, string t, string c, uint f);
    [DllImport("gdi32")] static extern IntPtr CreateSolidBrush(uint c);
    [DllImport("kernel32", CharSet = CharSet.Unicode)] static extern IntPtr GetModuleHandle(string? n);
    [DllImport("dwmapi")] static extern int DwmExtendFrameIntoClientArea(IntPtr h, ref MARGINS m);
    [DllImport("dwmapi")] static extern int DwmSetWindowAttribute(IntPtr h, int a, ref int v, int s);

    [ComImport, Guid("DC1C5A9C-E88A-4dde-A5A1-60F82A20AEF7")] class FileOpenDialogRCW { }
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct COMDLG_FILTERSPEC { public string pszName, pszSpec; }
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
        void SetFileTypes(uint n, [MarshalAs(UnmanagedType.LPArray)] COMDLG_FILTERSPEC[] specs);
        void SetFileTypeIndex(uint i); void GetFileTypeIndex(out uint i);
        void Advise(); void Unadvise();
        void SetOptions(uint o); void GetOptions(out uint o);
        void SetDefaultFolder(IShellItem i); void SetFolder(IShellItem i); void GetFolder(out IShellItem i); void GetCurrentSelection(out IShellItem i);
        void SetFileName([MarshalAs(UnmanagedType.LPWStr)] string n); void GetFileName([MarshalAs(UnmanagedType.LPWStr)] out string n);
        void SetTitle([MarshalAs(UnmanagedType.LPWStr)] string t);
        void SetOkButtonLabel([MarshalAs(UnmanagedType.LPWStr)] string t); void SetFileNameLabel([MarshalAs(UnmanagedType.LPWStr)] string t);
        void GetResult(out IShellItem i);
        void AddPlace(IShellItem i, int fdap); void SetDefaultExtension([MarshalAs(UnmanagedType.LPWStr)] string e);
        void Close(int hr); void SetClientGuid(ref Guid g); void ClearClientData(); void SetFilter(IntPtr f);
        void GetResults(out IntPtr e); void GetSelectedItems(out IntPtr e);
    }
}
