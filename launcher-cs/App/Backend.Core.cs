// SPDX-License-Identifier: GPL-3.0-or-later
using System.Diagnostics;
using System.Text.Json.Nodes;
using Uncharted.Logic;

namespace Uncharted.Launcher;

/// <summary>The settings, the pages' state and their small commands.</summary>
public sealed partial class Backend
{
    void RegisterCore()
    {
        // A launcher setting (settings.json, the launcher's own names): {key, value}
        On("set", m =>
        {
            var key = (string?)m["key"] ?? "";
            lock (gate)
            {
                if (key == "portable") { SetPortable((bool?)m["value"] ?? false); return; }   // (sends the state itself)
                if (Store.ByLauncher.TryGetValue(key, out var opt)) SetOption(opt, Store.Plain(m["value"]));
                // (only the settings the page's rows edit, with their values: PageSettings)
                // (refused: the page gets the state back as it is)
                else if (!PageSettings.Accept(key, m["value"], out var why)) Log.Write($"page: set {key} refused ({why})");
                else
                {
                    if (key == "extra_env" && GameFiles.Str(ls.S, key) != ((string?)m["value"] ?? ""))
                        Log.Write("Environment (extra variables for the game) set to: " + Privacy.Clean((string?)m["value"] ?? ""));
                    ls.S[key] = m["value"]?.DeepClone();
                    ls.SaveQuiet();
                }
            }
            SendState();
            if (key == "show_test_builds") SendVersions(null);
        });
        // An option of the store (bbport.ini key): {key, value}
        On("opt", m =>
        {
            lock (gate)
            {
                if (!Store.ByKey.TryGetValue((string?)m["key"] ?? "", out var opt)) return;
                SetOption(opt, Store.Plain(m["value"]));
            }
            SendState();
        });
        On("pickFolder", m =>
        {
            var key = (string?)m["key"] ?? "";
            if (!key.StartsWith("game_dir") && key != "user_dir") return;
            host.Invoke(() =>
            {
                var path = host.PickFolder(key == "user_dir" ? "Where saves and the shader cache are kept" : "The folder with eboot.bin");
                if (path == null) return;
                Task.Run(() =>
                {
                    lock (gate) { ls.S[key] = path; ls.SaveQuiet(); }
                    SendState();
                });
            });
        });
        On("open", m =>
        {
            var what = (string?)m["what"] ?? "";
            string path;
            lock (gate)
            {
                if (what == "log")
                {
                    var (folder, file) = GameEnv.LogLocation(paths, ls.S);
                    try { OpenFolder(folder, file); } catch (Exception e) { Toast(e.Message, "error"); }
                    return;
                }
                // (the folders of the folder rows only; never a file: Open must not start a program)
                if (what is not ("user_dir" or "game_dir" or "game_dir_u1" or "game_dir_u2" or "game_dir_u3")) return;
                path = GameFiles.Str(ls.S, what).Trim();
                if (what == "user_dir" && path.Length == 0) path = paths.UserDir;
                if (path.Length == 0) path = paths.DataDir;
            }
            // (a setting that names a file, from a hand-edited settings file: shown selected in its folder, never started)
            try { if (File.Exists(path)) OpenFolder(Path.GetDirectoryName(Path.GetFullPath(path))!, path); else OpenFolder(path); }
            catch (Exception e) { Toast(e.Message, "error"); }
        });
        On("url", m => OpenUrl((string?)m["url"] ?? ""));
        On("music", _ => RequestMusic());
        On("reset", m =>
        {
            if ((string?)m["id"] == "no") return;
            // Not while a game runs: it keeps its own copy of bbport.ini's options and input.ini's controls and writes
            // them back at its next in-game change (undoing the reset), and the controls it changed before the reset
            // would be lost (the reset's input.ini has no game header for the exit's import).
            if (GameBusy) { Toast("Close the game first: the game would put its settings back."); return; }
            lock (gate) { ls.Reset(); ls.SaveQuiet(); try { Controls.WriteInputIni(paths, ls.S); } catch { } }
            SendState();
            Toast("All settings are back to their defaults.", "gold");
        });
        On("clearCache", _ =>
        {
            if (!ClaimIdle()) { Toast("Close the game first."); return; }
            try { Shaders.ClearCache(paths); }
            catch (Exception e) { Toast(e.Message, "error"); return; }
            finally { ReleaseIdle(); }
            Toast("Shader cache cleared. The next start stutters for a while as it is rebuilt.");
            SendState();
        });
        On("shortcut", _ => MakeShortcut());
        On("notes", m => SendNotes(Notes.Read(paths), false, (bool?)m["card"] ?? false));
        On("refresh", _ => { lock (gate) ls.ReadStore(); SendState(); });
        On("controller", m => DetectController((bool?)m["test"] ?? false));
    }

    /// <summary>One option changed on a page: written to the store at once (with the members of a preset it sets), and
    /// its copy under the launcher's name kept in settings.json for older versions of the launcher.</summary>
    void SetOption(Option opt, object? value)
    {
        try { SetOptionIn(opt, value); }
        catch (StoreUnreadableException e) { Toast($"The option was not changed: {e.Message}. Try again in a moment.", "error"); }
    }

    void SetOptionIn(Option opt, object? value)
    {
        if (opt.Key == "hdr" && value is string hs) value = hs is "on" or "1" ? "1" : "0";
        if (opt.Key == "perf_display" && value is bool pb) value = pb ? "fps" : "off";
        var v = opt.Normal(value);
        if (v == null) return;
        var updates = new Dictionary<string, string> { [opt.Key] = v };
        if (opt.Sets.TryGetValue(v, out var members)) foreach (var (k, mv) in members) updates[k] = mv;
        // A member of a preset moved away from it: the preset says Custom (the in-game menu's rule).
        foreach (var preset in Store.Options.Where(o => o.Sets.Count > 0 && o.Key != opt.Key))
        {
            var cur = Store.Load(paths.IniPath).GetValueOrDefault(preset.Key, preset.Default);
            if (preset.Sets.TryGetValue(cur, out var set) && set.TryGetValue(opt.Key, out var want) && want != v && preset.Values.Any(x => x.Value == "custom"))
                updates[preset.Key] = "custom";
        }
        Store.WriteIni(paths.IniPath, updates);
        foreach (var (k, uv) in updates) ls.StoreSeen[k] = uv;
        foreach (var (k, node) in Store.ToLauncher(updates, LauncherSettings.AppDefaults)) ls.S[k] = node?.DeepClone();
        try { ls.Save(); } catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
    }

    void SetPortable(bool on)
    {
        try { ls.SetPortable(on); }
        catch (Exception e) { Toast("Could not move the launcher settings: " + e.Message, "error"); }
        SendState();
    }

    Dictionary<string, string>? lastStore;

    // ---------------- the state the pages show ----------------
    public void SendState()
    {
        try
        {
            StartGameArt(); Send(BuildState());   // (the covers follow a changed game folder)
            // (the home page's Continue follows new saves: the selected game's save folder watched while no game runs)
            string? dir; lock (gate) dir = Saves.SavedataDir(paths, ls.S, GameFiles.Str(ls.S, "start") is { } st && Tables.GameKeys.Contains(st) ? st : "u1");
            if (run == null) WatchSaves(dir);
        }
        catch (Exception e) { Log.Write("state: " + e); }
    }

    JsonObject BuildState()
    {
        JsonObject s; Dictionary<string, string> store;
        lock (gate)
        {
            s = (JsonObject)ls.S.DeepClone();
            // (a store held this moment: the page shows what it showed last)
            try { store = lastStore = Store.Load(paths.IniPath); }
            catch (StoreUnreadableException) { store = lastStore ?? Store.Defaults().Concat(ls.StoreSeen).GroupBy(kv => kv.Key).ToDictionary(g => g.Key, g => g.Last().Value); }
        }
        var start = GameFiles.Str(s, "start");
        if (!Tables.GameKeys.Contains(start)) start = "u1";
        bool unset = !Tables.GameKeys.Any(k => GameFiles.GameFolder(s, k).Length > 0);
        var games = new JsonArray();
        foreach (var g in Tables.Games)
        {
            var info = GameFiles.Info(GameFiles.GameFolder(s, g.Key));
            var prepared = Shaders.Prepared(paths, s, g.Key);
            var art = GameFiles.Str(s, "art_" + g.Key);
            games.Add(new JsonObject
            {
                ["key"] = g.Key, ["title"] = g.Title, ["subtitle"] = g.Subtitle,
                ["available"] = unset || GameFiles.Available(s, g.Key),
                ["set"] = GameFiles.GameFolder(s, g.Key).Length > 0,   // (no folder for this game: "Folder not set", not "Not in this folder")
                ["id"] = info?.Id, ["version"] = info?.Version, ["code"] = info != null ? GameFiles.GameCode(s, g.Key) : null,
                ["prepared"] = prepared, ["unsupported"] = GameFiles.UnsupportedVersion(s, g.Key),
                ["scan"] = GameFiles.NeedsIndexScan(s, g.Key), ["knownNoIndex"] = GameFiles.KnownCodeWithoutIndex(s, g.Key),
                ["art"] = art.Length > 0 && File.Exists(art) ? $"/local/art_{g.Key}?{File.GetLastWriteTimeUtc(art).Ticks}"
                    : gameArt != null && gameArt.ContainsKey(g.Key) ? $"/local/gameart/{g.Key}?{gameArtStamp}"
                    : gameArtPending ? null : $"img/{g.Key}.jpg",   // (a game with no art of its own: our drawn cover)
            });
        }
        var display = SystemInfo.DisplayMode();
        var o = new JsonObject
        {
            ["t"] = "state",
            ["version"] = version, ["portable"] = paths.Portable, ["frozen"] = paths.Frozen,
            ["settings"] = s, ["store"] = new JsonObject(store.Select(kv => KeyValuePair.Create(kv.Key, (JsonNode?)kv.Value))),
            ["games"] = games, ["collection"] = GameFiles.Available(s, "u1") && GameFiles.CollectionFolder(GameFiles.GameFolder(s, "u1")), ["start"] = start, ["cont"] = run == null ? ContinueInfo(s, start) : null, ["artFresh"] = gameArtFresh, ["uiLang"] = UiLanguage(store.GetValueOrDefault("ui_language") ?? ""),
            ["ready"] = ReadyText(s, start), ["prepStatus"] = PrepStatus(s, start),
            ["vram"] = vramMib, ["display"] = display is { } d ? new JsonObject { ["w"] = d.W, ["h"] = d.H, ["hz"] = d.Hz } : null,
            ["chain"] = Chain(store, display), ["vramNote"] = VramNote(store, display),
            ["fsres"] = new JsonArray(RenderSizes.FullscreenResolutions(SystemInfo.DisplayModes(), display is { } dm ? (dm.W, dm.H) : null).Select(x => (JsonNode)x).ToArray()),
            ["aa"] = new JsonArray(Upscalers.AvailableModes(paths).Select(x => (JsonNode)x).ToArray()),
            // (the Language option's list: [PS4 id, own voices] of the selected game's copy; null: the full list)
            ["langs"] = CopyLanguages(GameFiles.GameFolder(s, start)) is { } langs
                ? new JsonArray(langs.Select(c => (JsonNode)new JsonArray(c.Value, c.Voices)).ToArray()) : null,
            ["fsr4"] = Upscalers.Fsr4Status(paths),
            ["keys"] = new JsonObject(Controls.KeyBindings(s).Select(kv => KeyValuePair.Create(kv.Key, (JsonNode?)kv.Value))),
            ["running"] = run != null || starting, ["preparing"] = watch?.Preparing ?? false, ["entered"] = watch?.Entered ?? false,
            ["fixedEnv"] = new JsonArray(Store.Options.Where(op => op.Env.Any(n => Environment.GetEnvironmentVariable(n) != null)).Select(op => (JsonNode)op.Key).ToArray()),
        };
        if (run == null) o["status"] = new JsonObject { ["text"] = statusText ?? (GameFiles.Info(GameFiles.GameFolder(s, start)) != null ? "Ready: " + Tables.GameTitle(start) : "No game folder yet."), ["kind"] = statusKind ?? "muted" };
        else if (statusText != null) o["status"] = new JsonObject { ["text"] = statusText, ["kind"] = statusKind ?? "gold" };
        return o;
    }

    /// <summary>The line under the covers (refresh()).</summary>
    string ReadyText(JsonObject s, string start)
    {
        var info = GameFiles.Info(GameFiles.GameFolder(s, start));
        if (info == null) return "Choose the game folder (the one with eboot.bin) on the Game page.";
        bool unset = !Tables.GameKeys.Any(k => GameFiles.GameFolder(s, k).Length > 0);
        var missing = Tables.Games.Where(g => !(unset || GameFiles.Available(s, g.Key))).ToList();
        // (a game with no folder (games sold on their own, each in its own folder) is not set; one whose folder lacks it
        // (a collection without one of the games) is not in that folder)
        var notSet = missing.Where(g => GameFiles.GameFolder(s, g.Key).Length == 0).Select(g => g.Title).ToList();
        var notHere = missing.Where(g => GameFiles.GameFolder(s, g.Key).Length > 0).Select(g => g.Title).ToList();
        var ready = $"{info.Title} · {info.Id} · version {info.Version}";
        if (notHere.Count > 0) ready += "\nNot in this folder: " + string.Join(", ", notHere);
        if (notSet.Count > 0) ready += "\nFolder not set (Game page): " + string.Join(", ", notSet);
        if (GameFiles.UnsupportedVersion(s, start).Length > 0)
        {
            ready += $"\nShader preparation is off for this copy of the game (version {info.Version}): the port does not know where its shaders are yet.";
            if (GameFiles.KnownCodeWithoutIndex(s, start)) ready += " Advanced > Shader preparation can turn it on for this version.";
        }
        else if (GameFiles.NeedsIndexScan(s, start) && Shaders.Prepared(paths, s, start) != true)
            ready += $"\nNo shader index ships for this copy ({info.Id}): the first shader preparation reads all the game files once. This can take a very long time: leave it running, a progress bar shows how far it is.";
        return ready;
    }

    /// <summary>The Shader preparation line for a game (update_prep_status).</summary>
    JsonObject PrepStatus(JsonObject s, string key)
    {
        if (watch is { Preparing: true } && prepText != null) return new JsonObject { ["text"] = prepText, ["kind"] = "gold", ["percent"] = watch.PrepPercent };
        if (prepText != null) return new JsonObject { ["text"] = prepText, ["kind"] = "gold" };
        var title = Tables.GameTitle(key);
        var version = GameFiles.UnsupportedVersion(s, key);
        var prepared = Shaders.Prepared(paths, s, key);
        var (text, kind) = version.Length > 0 ? ($"{title}: off for this game version ({version}).", "muted")
            : prepared == null ? ($"{title}: no shader list for this game yet.", "muted")
            : prepared == true ? ($"{title}: shaders prepared.", "gold")
            : ($"{title}: not prepared yet (a few minutes, once).", "text");
        return new JsonObject { ["text"] = text, ["kind"] = kind };
    }

    /// <summary>The picture's sizes as the game will make them (picture_chain): "2288 × 960 → 3440 × 1440" (render →
    /// output), then "→ screen 3440 × 1440 (scaled)" in fullscreen at a lower Fullscreen resolution.</summary>
    JsonObject Chain(Dictionary<string, string> store, (int W, int H, int Hz)? display)
    {
        var output = RenderSizes.OutputSize(store, display);
        var sizes = RenderSizes.Compute(store.GetValueOrDefault("render_resolution"), output, () => vramMib > 0 && vramMib < SystemInfo.SmallCardMib,
                                        RenderSizes.RenderHeightAlign(Environment.GetEnvironmentVariable("BB_RENDER_HEIGHT_ALIGN")));
        static string Times(string t) => t.Replace("x", " × ");
        var outText = $"{output.W}x{output.H}";
        var chain = sizes is { } z ? Times(z.Render) + (z.Output != z.Render ? " → " + Times(z.Output) : "")
                                   : "1920 × 1080 (the game's own) → " + Times(outText);
        bool scaled = store.GetValueOrDefault("fullscreen") == "1" && display is { } d && (output.W, output.H) != (d.W, d.H);
        // (the English parts are translated by the page: "Picture: {}", "screen {} (scaled)", "1920 × 1080 (the game's own)")
        var screenPart = scaled ? $"screen {display!.Value.W} × {display.Value.H} (scaled)" : null;
        return new JsonObject
        {
            ["text"] = chain + (screenPart != null ? " → " + screenPart : ""), ["base"] = chain, ["scaledScreen"] = screenPart,
            ["render"] = sizes?.Render ?? "1920x1080", ["output"] = sizes?.Output ?? outText,
            ["screen"] = display is { } dd && store.GetValueOrDefault("fullscreen") == "1" ? $"{dd.W}x{dd.H}" : outText,
            ["fullscreenScreen"] = display is { } d3 ? $"{d3.W} × {d3.H}" : null,
        };
    }

    string VramNote(Dictionary<string, string> store, (int W, int H, int Hz)? display)
    {
        if (!(vramMib > 0 && vramMib < SystemInfo.SmallCardMib)) return "";
        var sizes = RenderSizes.Compute(store.GetValueOrDefault("render_resolution"), RenderSizes.OutputSize(store, display), () => true);
        var (w, h) = sizes is { } sz ? (int.Parse(sz.Render.Split('x')[0]), int.Parse(sz.Render.Split('x')[1])) : (1920, 1080);
        if (w * h <= 1920 * 1080) return "";
        return $"Your graphics card has {Math.Round(vramMib / 1024.0)} GB of video memory: above 1920 × 1080 the game may not fit in it and can run at half speed or stutter. 1920 × 1080, Automatic or Performance is recommended; FSR needs about 350 MB less video memory than DLSS.";
    }

    void SendNotes(List<(string Version, string Text)> notes, bool afterUpdate, bool card = false)
    {
        var arr = new JsonArray();
        foreach (var (v, t) in notes) arr.Add(new JsonObject { ["version"] = v, ["text"] = t });
        Send(new JsonObject { ["t"] = "notes", ["notes"] = arr, ["afterUpdate"] = afterUpdate, ["card"] = card });
    }

    // ---------------- desktop shortcut ----------------
    /// <summary>What shortcuts and the Steam entry start: the installation's Uncharted.exe, which every release has
    /// (its window hands over to this launcher, its --play starts the game), never a path under versions\ (a launcher
    /// started from a kept backup), and never UnchartedLauncher.exe, which a release before it lacks: a switch back
    /// moves it into versions\, where Prune or Remove backups later deletes it. A source tree: this exe.</summary>
    string ShortcutTarget()
    {
        var py = Path.Combine(installation, "Uncharted.exe");
        return File.Exists(py) ? py : Environment.ProcessPath ?? Path.Combine(paths.PortDir, "UnchartedLauncher.exe");
    }

    void MakeShortcut()
    {
        // Uncharted.lnk to the installation's Uncharted.exe (as the Python launcher's: ShortcutTarget), made through the
        // shell's IShellLinkW: the paths are values, never script text (a folder named "$(...)" or "Drake’s" is safe)
        var exe = ShortcutTarget();
        try
        {
            // The icon: the collection's box art from the player's own game folder (ShortcutIcon, into the saves
            // folder, which updates and version changes keep); the launcher's own icon when there is none.
            var icon = exe;
            try
            {
                string art; lock (gate) art = GameFiles.BoxArtFolder(ls.S);
                var ico = Path.Combine(paths.UserDir, "Uncharted.ico");
                Directory.CreateDirectory(paths.UserDir);
                if (!string.IsNullOrEmpty(art) && ShortcutIcon.Write(art, ico)) icon = ico;
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { Log.Write($"shortcut icon: {e.Message}"); }
            ShellLink.Create(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), "Uncharted.lnk"),
                             exe, "", installation, icon, 0);
            Toast("Shortcut created on the desktop.", "gold");
        }
        catch (Exception e) { Toast(e.Message, "error"); }
    }

    // ---------------- controller (bb-probe --controller-info / --controller-test N) ----------------
    // ---------------- the controller: probed at start, on the Controls page, and when a device comes or goes ----------------
    readonly object probeGate = new();
    CancellationTokenSource? deviceDebounce;

    void DetectController(bool test)
    {
        if (GameBusy) { SendController("", "Unavailable while the game is running.", false, false); return; }
        int strength; lock (gate) strength = Controls.VibrationStrength(ls.S);
        ControllerInfo info;
        lock (probeGate) info = Controllers.Probe(paths, test, strength);
        var name = info.Connected ? info.Name : "";
        Log.Write($"controller: {(info.Connected ? info.Name : "none")} ({info.Status})");
        SendController(info.Name, info.Status, info.CanTest, info.Connected);
    }

    /// <summary>A device arrived or left (WM_DEVICECHANGE, HID and XInput classes): the probe again after 500 ms of quiet,
    /// in the background, never while the game runs.</summary>
    public void DevicesChanged()
    {
        var cts = new CancellationTokenSource();
        Interlocked.Exchange(ref deviceDebounce, cts)?.Cancel();
        Task.Delay(500, cts.Token).ContinueWith(t => { if (!t.IsCanceled && run == null) DetectController(false); }, TaskScheduler.Default);
    }

    // The last answer is kept and sent again when the page says ready: the start-up probe can answer before the page
    // has loaded, and that message would be lost (the Controller quick fact stayed "—").
    JsonObject? lastController;
    void SendController(string name, string status, bool canTest, bool connected = false)
    {
        var m = new JsonObject { ["t"] = "controller", ["name"] = name, ["status"] = status, ["canTest"] = canTest, ["connected"] = connected };
        lastController = m;
        Send(m);
    }
    void ResendController() { if (lastController?.DeepClone() is JsonObject m) Send(m); }

    /// <summary>The launcher's language: the chosen one, or (Automatic) the Windows display language when the launcher
    /// has it (port_options.ui_language), else English.</summary>
    static string UiLanguage(string chosen)
    {
        if (chosen.Length > 0) return chosen;
        try
        {
            var primary = GetUserDefaultUILanguage() & 0x3ff;
            return primary switch { 0x0a => "es", 0x16 => "pt", 0x0c => "fr", 0x19 => "ru", 0x07 => "de", 0x10 => "it", 0x11 => "ja", _ => "en" };
        }
        catch { return "en"; }
    }
    [System.Runtime.InteropServices.DllImport("kernel32")] static extern ushort GetUserDefaultUILanguage();
}
