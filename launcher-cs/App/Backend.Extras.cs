// SPDX-License-Identifier: GPL-3.0-or-later
using System.Diagnostics;
using System.Text.Json.Nodes;
using Uncharted.Logic;

namespace Uncharted.Launcher;

/// <summary>Add to Steam, the cover pictures, preparing all three games.</summary>
public sealed partial class Backend
{
    readonly Queue<string> prepQueue = new();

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
            var exe = Environment.ProcessPath!;
            try
            {
                foreach (var config in configs)
                    Steam.AddShortcut(Path.Combine(config, "shortcuts.vdf"), "Uncharted: The Nathan Drake Collection", exe, paths.PortDir, exe, "--play");
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException or InvalidDataException)
            { Toast("Could not add the game to Steam: " + e.Message, "error"); return; }
            if (restart) try { Process.Start(new ProcessStartInfo("steam://open/games") { UseShellExecute = true }); } catch { }
            Toast("The collection is in your Steam library. It starts with the settings saved in this launcher.", "gold");
        });

        // ---- the covers: the player's own picture for a game (art_u1..3), or back to ours ----
        On("art", m =>
        {
            var key = (string?)m["key"] ?? "";
            if (!Tables.GameKeys.Contains(key)) return;
            if ((bool?)m["reset"] == true) { lock (gate) { ls.S["art_" + key] = ""; ls.SaveQuiet(); } SendState(); return; }
            host.Invoke(() =>
            {
                var path = host.PickFile("A picture for " + Tables.GameTitle(key), "Pictures (*.png, *.jpg, *.webp)", "*.png;*.jpg;*.jpeg;*.webp");
                if (path == null) return;
                Task.Run(() => { lock (gate) { ls.S["art_" + key] = path; ls.SaveQuiet(); } SendState(); });
            });
        });

        // ---- Prepare all three games: one after the other, prepared ones and ones without a list skipped ----
        On("prepareAll", _ =>
        {
            if (run != null) return;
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
