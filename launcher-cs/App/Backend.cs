// SPDX-License-Identifier: GPL-3.0-or-later
// The message pattern (page commands {t:'cmd', c:name}, state parts back) follows the Triforce launcher's Backend.cs
// (GPL-3.0-or-later); the commands and state are the Uncharted launcher's.
using System.Diagnostics;
using System.Text.Json.Nodes;
using Uncharted.Launcher.Host;
using Uncharted.Logic;

namespace Uncharted.Launcher;

/// <summary>The launcher's side of the page. Page -> launcher: {t:'ready'}, {t:'win', a:'min'|'close'}, {t:'log', s},
/// {t:'cmd', c, ...}. Launcher -> page: {t:'schema'} once, {t:'state', ...parts}, {t:'log', text}, {t:'toast', text,
/// kind}, {t:'ask', ...}. Commands run on a worker thread; the settings are guarded by `gate`.</summary>
public sealed partial class Backend
{
    readonly IHost host;
    readonly Content content;
    readonly Paths paths;
    readonly object gate = new();
    readonly Dictionary<string, Action<JsonNode>> cmds = new();
    LauncherSettings ls;
    int vramMib;
    readonly string version;

    public Backend(IHost host, Content content, Paths paths, string launcherData)
    {
        this.host = host; this.content = content; this.paths = paths;
        artCache = Path.Combine(launcherData, "art");
        version = Headless.PortVersion(paths);
        // (a version change stopped halfway is undone before anything else reads the installation; never while a
        // switcher or installer works on it: Program opens no window then, and this checks again)
        installation = Instances.Installation(paths.PortDir);
        try
        {
            if (!Instances.Held("switch", installation))
            {
                repaired = Versions.RepairInterrupted(paths.PortDir);
                // started from a kept backup (versions/<release>/UnchartedLauncher.exe) after a switch stopped halfway:
                // the installation it belongs to is two folders up
                if (repaired == null && installation != paths.PortDir) repaired = Versions.RepairInterrupted(installation);
            }
        }
        catch (Exception e) { Log.Write("switch repair: " + e.Message); }
        ls = LauncherSettings.Load(paths);
        Log.Write("settings read");
        StartGameArt();
        content.PageFilter = PageFilter;
        content.Local = LocalFile;
        RegisterCore();
        RegisterPlay();
        RegisterVersions();
        RegisterExtras();
        RegisterPages();
        if (ls.On("check_updates")) Task.Run(() => CheckUpdate(false));
        // (start-up, as the Python launcher: the cleared caches deleted, the card's memory asked, the old update folder)
        Task.Run(() => Shaders.DeleteClearedCaches(paths));
        Task.Run(() => { vramMib = SystemInfo.DetectVram(paths); Log.Write($"graphics card memory: {vramMib} MiB"); SendState(); });
        Task.Run(() => DetectController(false));   // (the home page's quick fact from the start)
        Task.Run(() =>
        {
            // (what a finished update or switch left behind; only with the switch role held here, so never under a
            // switcher or installer that runs from it, or a download going into it)
            var update = paths.UpdateDir;
            if (!paths.Frozen || !Directory.Exists(update) || paths.PortDir.StartsWith(update, StringComparison.OrdinalIgnoreCase)) return;
            using var claim = Instances.Claim("switch", installation);
            if (claim == null) { Log.Write("update folder kept: a switch or update is running"); return; }
            Versions.RemoveTree(update, true);
        });
    }

    readonly string installation;

    void On(string name, Action<JsonNode> handler) => cmds[name] = handler;

    public void OnMessage(string json, string[] files)
    {
        JsonNode? m;
        try { m = JsonNode.Parse(json); } catch { Log.Write("bad message " + json); return; }
        if (m == null) return;
        switch ((string?)m["t"])
        {
            case "ready": Log.Write("page: ready"); OnReady(); break;
            case "win":
                switch ((string?)m["a"])
                {
                    case "min": host.Minimize(); break;
                    case "close": RequestClose(); break;
                }
                break;
            case "log": Log.Write("page: " + (string?)m["s"]); break;
            case "cmd":
                var c = (string?)m["c"] ?? "";
                if (cmds.TryGetValue(c, out var h))
                    Task.Run(() =>
                    {
                        try { h(m); }
                        catch (Exception e) { Log.Write("cmd " + c + ": " + e); Toast("Something went wrong: " + e.Message, "error"); }
                    });
                else Log.Write("unhandled cmd " + c);
                break;
        }
    }

    // ---------------- talking to the page ----------------
    void Send(JsonObject o) => host.Post(o.ToJsonString());
    public void Toast(string text, string kind = "info") => Send(new JsonObject { ["t"] = "toast", ["text"] = text, ["kind"] = kind });
    /// <summary>A question with buttons; the pressed button's id comes back as the command `reply` with {id, ctx}.</summary>
    public void Ask(string title, string text, string reply, IEnumerable<(string id, string label, bool main)> buttons, string? ctx = null)
    {
        var arr = new JsonArray();
        foreach (var (id, label, main) in buttons) arr.Add(new JsonObject { ["id"] = id, ["label"] = label, ["main"] = main });
        Send(new JsonObject { ["t"] = "ask", ["title"] = title, ["text"] = text, ["reply"] = reply, ["buttons"] = arr, ["ctx"] = ctx });
    }
    void Go(string page) => Send(new JsonObject { ["t"] = "go", ["page"] = page });

    string? repaired;

    void OnReady()
    {
        if (repaired != null) { Toast(repaired, repaired.Contains("could not") ? "error" : "gold"); repaired = null; }
        if (ls.Unreadable is { } un) Toast($"The launcher's settings could not be read ({un}): they are not saved this time, so nothing is written over them. Close the launcher and start it again.", "error");
        if (ls.KeptBroken is { } kb) Toast($"The launcher's settings file was damaged and starts again from the defaults; the old file is kept as {Path.GetFileName(kb)}.", "error");
        if (ls.StoreProblem is { } sp) Toast($"The game's settings file could not be read ({sp}): the launcher shows its own copies of the options and changes only the ones you change.", "error");
        var schema = (JsonObject)JsonNode.Parse(Tables.OptionsText())!;
        schema["t"] = "schema";
        var L = Tables.Launcher;
        foreach (var k in new[] { "button_actions", "stick_actions", "menu_action", "pad_buttons", "games", "ui_languages",
                                  "switch_cheats", "switch_cheat_titles", "hdr_modes", "app_defaults" })
            schema["l_" + k] = L[k]!.DeepClone();
        Send(schema);
        SendState();
        ResendController();
        // This version's release notes, once (the first start after an update).
        lock (gate)
        {
            if (GameFiles.Str(ls.S, "notes_seen") != version && !ls.On("notes_hide_after_update"))
            {
                ls.S["notes_seen"] = version;
                ls.SaveQuiet();
                var current = Notes.Read(paths, 1).Where(n => Py.CompareTuples(Py.VersionTuple(n.Version), Py.VersionTuple(version)) == 0).ToList();
                if (current.Count > 0) SendNotes(current, true);
            }
        }
    }

    string PageFilter(string html)
    {
        lock (gate)
        {
            if (ls.On("rail_wide")) html = html.Replace("<div class=\"win\"", "<div class=\"win rwide\"");
            var scale = GameFiles.Str(ls.S, "launcher_text_size");
            if (scale is "large" or "larger") html = html.Replace("<html lang=\"en\"", $"<html lang=\"en\" class=\"text-{scale}\"");
        }
        return html;
    }

    readonly Dictionary<string, string> artPicked = new();   // the picture editor's chosen pictures, not saved yet

    /// <summary>local/art_u1 etc.: the player's own cover pictures (settings art_u1..3, art_banner).</summary>
    (byte[] data, string mime)? LocalFile(string name)
    {
        if (name.StartsWith("save/") || name.StartsWith("trophy/")) return PagePicture(name);
        if (name.StartsWith("gameart/")) return GameArtFile(name);
        if (name.StartsWith("artpick/"))
        {   // (the picture editor's preview of a picture chosen but not saved yet)
            string? picked; lock (gate) artPicked.TryGetValue(name["artpick/".Length..], out picked);
            return picked != null && ArtCrop.ImageKind(picked) is { } kind ? (File.ReadAllBytes(picked), ArtCrop.Mime(kind)) : null;
        }
        if (name == "music/menu") return musicWav != null && File.Exists(musicWav) ? (File.ReadAllBytes(musicWav), "audio/wav") : null;
        // (only the four cover pictures, and only when the file is a picture: never any other file a setting names)
        var key = Path.GetFileNameWithoutExtension(name);
        if (key is not ("art_u1" or "art_u2" or "art_u3" or "art_banner")) return null;
        string path;
        lock (gate) path = GameFiles.Str(ls.S, key);
        if (path.Length == 0 || !File.Exists(path) || ArtCrop.ImageKind(path) is not { } art) return null;
        return (File.ReadAllBytes(path), ArtCrop.Mime(art));
    }

    void RequestClose()
    {
        lock (gate) { try { ls.Save(); } catch (Exception e) { Log.Write("save at close: " + e.Message); } }
        closed = true;
        host.Close();
    }
    volatile bool closed;

    // ---------------- the window's remembered place (WindowPlace) ----------------
    public WindowPlace.Saved? LoadPlace() { lock (gate) return WindowPlace.Read(ls.S); }
    public void SavePlace(WindowPlace.Saved p, bool now)
    {
        lock (gate) { ls.S["window_place"] = WindowPlace.ToJson(p); if (now) ls.SaveQuiet(); }
    }

    public void Shutdown()
    {
        lock (gate) { try { ls.Save(); } catch { } }
        // A game still running: its reader thread (a foreground thread) keeps this process alive until it exits, so
        // last_run.log gets the whole run and the scripts never print into a pipe nobody reads.
    }

    static void OpenUrl(string url)
    {
        // (https only: every link the launcher has is one; nothing else reaches the shell)
        if (!Uri.TryCreate(url, UriKind.Absolute, out var u) || u.Scheme != Uri.UriSchemeHttps) return;
        try { Process.Start(new ProcessStartInfo(u.AbsoluteUri) { UseShellExecute = true }); } catch { }
    }

    static void OpenFolder(string path, string? select = null)
    {
        if (select != null && File.Exists(select))
        {
            if (OperatingSystem.IsWindows()) { Process.Start("explorer.exe", $"/select,\"{Path.GetFullPath(select)}\""); return; }
            path = Path.GetDirectoryName(Path.GetFullPath(select)) ?? path; // (Linux: the file's folder, xdg-open below)
        }
        Directory.CreateDirectory(path);
        Process.Start(new ProcessStartInfo(path) { UseShellExecute = true });
    }
}
