// SPDX-License-Identifier: GPL-3.0-or-later
using System.Diagnostics;
using System.Text.Json.Nodes;
using Uncharted.Logic;

namespace Uncharted.Launcher;

/// <summary>Add to Steam, the cover pictures, preparing all three games.</summary>
public sealed partial class Backend
{
    readonly Queue<string> prepQueue = new();
    bool fsr4Busy;

    void RegisterExtras()
    {
        // ---- Add to Steam (add_to_steam): a non-Steam game that starts this launcher with --play ----
        On("steam", m =>
        {
            var steam = Steam.Folder();
            var configs = steam != null ? Steam.UserConfigs(steam) : new();
            if (steam == null || configs.Count == 0) { Toast("Steam was not found on this PC (or nobody has signed in to it yet).", "error"); return; }
            bool restart = false;
            if (Steam.Running())
            {
                if ((string?)m["id"] != "yes")
                {
                    Ask("Add to Steam", "Steam has to close while the game is added; it starts again afterwards. Close Steam now?", "steam",
                        new[] { ("yes", "Close Steam", true), ("no", "Cancel", false) });
                    return;
                }
                Process.Start(new ProcessStartInfo(Path.Combine(steam, "steam.exe"), "-shutdown") { UseShellExecute = false, CreateNoWindow = true });
                var until = DateTime.UtcNow.AddSeconds(30);
                while (Steam.Running() && DateTime.UtcNow < until) Thread.Sleep(500);
                if (Steam.Running()) { Toast("Steam did not close. Close it yourself and try again.", "error"); return; }
                Thread.Sleep(1000);
                restart = true;
            }
            lock (gate) ls.SaveQuiet();
            // (the installation's Uncharted.exe: every release has it, and its --play starts the game; this launcher's
            // own exe is missing from a release before it and moves into versions\ with a switch)
            var exe = ShortcutTarget();
            var older = new[] { Path.Combine(installation, "UnchartedLauncher.exe"), Environment.ProcessPath ?? "" }.Where(x => x.Length > 0 && x != exe).ToArray();
            try
            {
                const string title = "Uncharted: The Nathan Drake Collection";
                string art; lock (gate) art = GameFiles.GameFolder(ls.S, "u1") is { Length: > 0 } u1 && Directory.Exists(u1) ? u1 : GameFiles.GameFolder(ls.S, "u2");
                foreach (var config in configs)
                {
                    Steam.AddShortcut(Path.Combine(config, "shortcuts.vdf"), title, exe, installation, exe, "--play", older);
                    // Library pictures (cover, header, hero) from the box art of the player's own game folder, made
                    // here and written only into Steam's grid folder; a nicety: the shortcut works without them.
                    try { Log.Write($"steam: pictures {string.Join(", ", SteamArt.Write(art, Path.Combine(config, "grid"), Steam.ShortcutId($"\"{exe}\"", title)).Select(Path.GetFileName))}"); }
                    catch (Exception e) { Log.Write("steam: pictures not made: " + e.Message); }
                }
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException or InvalidDataException)
            { Toast("Could not add the game to Steam: " + e.Message, "error"); return; }
            if (restart) try { Process.Start(new ProcessStartInfo("steam://open/games") { UseShellExecute = true }); } catch { }
            Toast("The collection is in your Steam library. It starts with the settings saved in this launcher.", "gold");
        });

        // ---- FSR 4: the player's own download of the third party's files, then the port's passes built here ----
        On("fsr4", m =>
        {
            if (fsr4Busy) return;
            if ((string?)m["id"] != "yes")
            {
                Ask("AMD FSR 4 files", "FSR 4 is not included with the port. This downloads the FSR 4 files published by FireBurn/Q2RTX on GitHub (about 33 MB) into the fsr4_shaders folder, then builds the port's faster versions of two of their passes on this PC. The files come from that third party, not from this port, and AMD has not licensed them for this use: download them only if you are fine with that.",
                    "fsr4", new[] { ("yes", "Download", true), ("no", "Cancel", false) });
                return;
            }
            fsr4Busy = true;
            Send(new System.Text.Json.Nodes.JsonObject { ["t"] = "fsr4", ["text"] = "Downloading…", ["busy"] = true });
            string? why;
            try { why = Upscalers.Fsr4Download(paths, t => Send(new System.Text.Json.Nodes.JsonObject { ["t"] = "fsr4", ["text"] = t, ["busy"] = true })); }
            catch (Exception e) { why = e.Message; }
            fsr4Busy = false;
            Send(new System.Text.Json.Nodes.JsonObject { ["t"] = "fsr4", ["text"] = Upscalers.Fsr4Status(paths), ["busy"] = false });
            if (why != null) Toast("FSR 4 download failed: " + why, "error");
            SendState();   // (FSR 4 joins the anti-aliasing choices)
        });

        // ---- the covers: the player's own picture for a game (art_u1..3), or back to ours ----
        // (the page's checks, page_checks.ps1: the picture "chosen" without a dialog; only in a test run, never through
        // the page's "set", which takes no picture path)
        static string? TestPick() =>
            Environment.GetEnvironmentVariable("UNCHARTED_TEST_ROOT") is { Length: > 0 } && Environment.GetEnvironmentVariable("UNCHARTED_TEST_PICK") is { Length: > 0 } p ? p : null;
        On("art", m =>
        {
            var key = (string?)m["key"] ?? "";
            if (!Tables.GameKeys.Contains(key)) return;
            if ((bool?)m["reset"] == true) { lock (gate) { ls.S["art_" + key] = ""; ls.SaveQuiet(); } SendState(); return; }
            host.Invoke(() =>
            {
                var path = TestPick() ?? host.PickFile("A picture for " + Tables.GameTitle(key), "Pictures (*.png, *.jpg, *.webp)", "*.png;*.jpg;*.jpeg;*.webp");
                if (path == null) return;
                Task.Run(() => { lock (gate) { ls.S["art_" + key] = path; ls.SaveQuiet(); } SendState(); });
            });
        });
        // The picture editor (the page's #artEd, as the Python launcher's edit_art): Choose image picks a picture to
        // preview (served as local/artpick/<game> until saved; the file stays where it is, never copied); Save keeps the
        // chosen picture (or the current one, or ours) with its zoom 1-3 and focus point 0-1 in art_crops.
        On("art.pick", m =>
        {
            var key = (string?)m["key"] ?? "";
            if (!Tables.GameKeys.Contains(key)) return;
            host.Invoke(() =>
            {
                var path = TestPick() ?? host.PickFile("A picture for " + Tables.GameTitle(key), "Pictures (*.png, *.jpg, *.webp)", "*.png;*.jpg;*.jpeg;*.webp");
                if (path == null) return;
                if (ArtCrop.ImageKind(path) == null) { Toast("This image could not be opened: not a PNG, JPEG or WebP picture.", "error"); return; }
                lock (gate) artPicked[key] = path;
                Send(new System.Text.Json.Nodes.JsonObject { ["t"] = "artpicked", ["key"] = key, ["url"] = $"/local/artpick/{key}?{DateTime.UtcNow.Ticks}" });
            });
        });
        On("art.save", m =>
        {
            var key = (string?)m["key"] ?? "";
            if (!Tables.GameKeys.Contains(key)) return;
            var source = (string?)m["source"] ?? "current";   // picked | current | ours
            lock (gate)
            {
                if (source == "picked" && artPicked.TryGetValue(key, out var picked)) ls.S["art_" + key] = picked;
                else if (source == "ours") ls.S["art_" + key] = "";
                var crops = ls.S["art_crops"] as System.Text.Json.Nodes.JsonObject ?? new System.Text.Json.Nodes.JsonObject();
                crops[key] = ArtCrop.Normal(m["crop"]);
                ls.S["art_crops"] = crops.DeepClone();
                artPicked.Remove(key);
                ls.SaveQuiet();
            }
            SendState();
        });

        // ---- Prepare all three games: one after the other, prepared ones and ones without a list skipped ----
        On("prepareAll", _ =>
        {
            if (GameBusy) return;
            lock (gate)
            {
                prepQueue.Clear();
                foreach (var k in Tables.GameKeys)
                    if (GameFiles.Available(ls.S, k) && Shaders.List(paths, k) != null && GameFiles.UnsupportedVersion(ls.S, k).Length == 0
                        && Shaders.Prepared(paths, ls.S, k) != true)
                        prepQueue.Enqueue(k);
            }
            if (prepQueue.Count == 0) { Toast("All three games are prepared.", "gold"); return; }
            Play(prepQueue.Dequeue(), true, false);
        });
    }

    /// <summary>After a preparation ended: the next game of Prepare all (not after Stop or a failure).</summary>
    void NextPreparation(int code, bool stopping)
    {
        if (stopping || code != 0) { prepQueue.Clear(); return; }
        if (prepQueue.Count > 0) Task.Run(() => Play(prepQueue.Dequeue(), true, false));
    }
}
