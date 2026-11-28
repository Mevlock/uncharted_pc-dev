// SPDX-License-Identifier: GPL-3.0-or-later
using Uncharted.Logic;

namespace Uncharted.Launcher;

/// <summary>The covers from the player's own game files (GameArt): made in the background at the first start (the
/// page shows empty frames meanwhile, then fades them in), cached in the launcher's data folder for later starts. The
/// player's own picture always wins; our drawn covers are the fallback when the files cannot be read.</summary>
public sealed partial class Backend
{
    readonly string artCache;
    Dictionary<string, string>? gameArt;
    bool gameArtPending, gameArtFresh;
    long gameArtStamp;
    string? gameArtFolder;

    // (SendState calls this from any thread: the decision is taken under artGate, and one Covers run at a time writes
    // the PNGs, artMake)
    readonly object artGate = new(), artMake = new();

    void StartGameArt()
    {
        string folder;
        lock (gate) folder = GameFiles.GameFolder(ls.S, "u1");
        lock (artGate)
        {
            if (folder == gameArtFolder && (gameArt != null || gameArtPending)) return;
            gameArtFolder = folder;
            gameArt = null; gameArtPending = false;
            if (folder.Length == 0 || GameArt.MenuPak(folder) == null) return;
            var key = Path.Combine(artCache, "covers.key");
            if (File.Exists(key) && Tables.GameKeys.All(g => File.Exists(Path.Combine(artCache, $"cover_{g}.png"))))
            {
                // (a cached set is checked against the pak again: Covers returns at once when it still fits)
                try { lock (artMake) gameArt = GameArt.Covers(folder, artCache); gameArtStamp = File.GetLastWriteTimeUtc(key).Ticks; if (gameArt != null) return; } catch { }
            }
            gameArtPending = true;
        }
        Task.Run(() =>
        {
            Dictionary<string, string>? made = null;
            try { lock (artMake) made = GameArt.Covers(folder, artCache); }
            catch (Exception e) { Log.Write("covers from the game files: " + e.Message); }
            lock (artGate)
            {
                if (gameArtFolder != folder) return;
                gameArt = made; gameArtFresh = made != null; gameArtPending = false;
                gameArtStamp = DateTime.UtcNow.Ticks;
            }
            SendState();
        });
    }

    (byte[] data, string mime)? GameArtFile(string name)
    {
        var g = name["gameart/".Length..];
        return gameArt != null && gameArt.TryGetValue(g, out var f) && File.Exists(f) ? (File.ReadAllBytes(f), "image/png") : null;
    }

    string? musicWav;
    bool musicBusy;

    /// <summary>The menu theme from the game files, decoded once in the background (about a second) and cached; the
    /// page is told where to fetch it.</summary>
    void RequestMusic()
    {
        if (musicWav != null) { Send(new System.Text.Json.Nodes.JsonObject { ["t"] = "music", ["url"] = "/local/music/menu" }); return; }
        if (musicBusy) return;
        string folder; lock (gate) folder = GameFiles.GameFolder(ls.S, "u1");
        if (folder.Length == 0 || GameMusic.File_(folder) == null) { Send(new System.Text.Json.Nodes.JsonObject { ["t"] = "music", ["none"] = true }); return; }
        musicBusy = true;
        Task.Run(() =>
        {
            try { musicWav = GameMusic.MenuWav(folder, artCache); }
            catch (Exception e) { Log.Write("music from the game files: " + e.Message); }
            musicBusy = false;
            Send(musicWav != null ? new System.Text.Json.Nodes.JsonObject { ["t"] = "music", ["url"] = "/local/music/menu" }
                                  : new System.Text.Json.Nodes.JsonObject { ["t"] = "music", ["none"] = true });
        });
    }
}
