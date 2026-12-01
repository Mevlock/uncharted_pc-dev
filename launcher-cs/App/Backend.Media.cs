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

    // The languages the selected game's copy has (Languages: the game's own table, read by scripts/game_languages.py):
    // read in the background once per copy (langStamp: folder, program and parameters), the Language option's list
    // shows them then; until then, and when the copy cannot be read, the full list.
    readonly object langGate = new();
    readonly Dictionary<string, List<Languages.Choice>?> langKnown = new();
    readonly HashSet<string> langPending = new();

    /// <summary>The selected copy's languages when they are known; null: not yet, or not readable. Starts the read.</summary>
    List<Languages.Choice>? CopyLanguages(string folder)
    {
        var stamp = Languages.Stamp(folder);
        if (stamp.Length == 0) return null;
        lock (langGate)
        {
            if (langKnown.TryGetValue(stamp, out var known)) return known;
            if (!langPending.Add(stamp)) return null;
        }
        Task.Run(() =>
        {
            List<Languages.Choice>? list = null;
            try { list = Languages.Read(paths, folder, Log.Write); }
            catch (Exception e) { Log.Write("languages of the game copy: " + e.Message); }
            if (list != null) Log.Write($"languages of the game copy in {Privacy.Clean(folder)}: {string.Join(" ", list.Select(c => c.Value + (c.Voices ? "v" : "")))} (PS4 ids; v: own voices)");
            lock (langGate) { langKnown[stamp] = list; langPending.Remove(stamp); }
            SendState();
        });
        return null;
    }

    void StartGameArt()
    {
        // The covers from whichever game is set: the menu.pak of the collection front end from any set folder that has
        // it (the collection's, or Uncharted 1 sold on its own), else each set game's own box art (a game sold on its
        // own: Uncharted 2 or 3 alone have no menu.pak), else our drawn covers.
        string folder;
        Dictionary<string, string> own;
        lock (gate)
        {
            var s = ls.S;
            folder = GameArt.MenuPakFolder(new[] { GameFiles.GameFolder(s, "u1"), GameFiles.Str(s, "game_dir").Trim(),
                                                   GameFiles.GameFolder(s, "u2"), GameFiles.GameFolder(s, "u3") }) ?? "";
            own = Tables.GameKeys.Select(k => (k, f: GameFiles.GameFolder(s, k)))
                .Where(x => x.f.Length > 0 && Directory.Exists(x.f) && !GameFiles.CollectionFolder(x.f)).ToDictionary(x => x.k, x => x.f);
        }
        if (folder.Length == 0)
        {
            var sig = "icons|" + string.Join("|", own.Select(kv => kv.Key + "=" + kv.Value));
            lock (artGate)
            {
                if (sig == gameArtFolder && (gameArt != null || gameArtPending)) return;
                gameArtFolder = sig; gameArt = null; gameArtPending = own.Count > 0;
            }
            if (own.Count == 0) return;
            Task.Run(() =>
            {
                Dictionary<string, string>? made = null;
                try { lock (artMake) made = GameArt.CoversFromIcons(own, artCache); }
                catch (Exception e) { Log.Write("covers from the games' own box art: " + e.Message); }
                // (a game that is not set shows the set game's box art too, so the three tiles match; once a folder with
                // the menu.pak is set, all three become the front end's covers. A player's own cover, art_<game>, wins.)
                if (made is { Count: > 0 })
                {
                    var first = made[Tables.GameKeys.First(made.ContainsKey)];
                    foreach (var g in Tables.GameKeys) made.TryAdd(g, first);
                }
                lock (artGate)
                {
                    if (gameArtFolder != sig) return;
                    gameArt = made is { Count: > 0 } ? made : null; gameArtFresh = gameArt != null; gameArtPending = false;
                    gameArtStamp = DateTime.UtcNow.Ticks;
                }
                SendState();
            });
            return;
        }
        lock (artGate)
        {
            if (folder == gameArtFolder && (gameArt != null || gameArtPending)) return;
            gameArtFolder = folder;
            gameArt = null; gameArtPending = false;
            if (GameArt.MenuPak(folder) == null) return;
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
        // (from whichever game is set: the front end's theme where a set folder has it, else a game sold on its own's
        // home-screen music, GameMusic.Source)
        string? src;
        lock (gate)
        {
            var s = ls.S;
            src = GameMusic.Source(new[] { GameFiles.GameFolder(s, "u1"), GameFiles.Str(s, "game_dir").Trim(), GameFiles.GameFolder(s, "u2"), GameFiles.GameFolder(s, "u3") },
                                   Tables.GameKeys.Select(k => GameFiles.GameFolder(s, k)).Where(f => f.Length > 0 && Directory.Exists(f) && !GameFiles.CollectionFolder(f)));
        }
        if (src == null) { Send(new System.Text.Json.Nodes.JsonObject { ["t"] = "music", ["none"] = true }); return; }
        musicBusy = true;
        Task.Run(() =>
        {
            try { musicWav = GameMusic.WavFrom(src, artCache); }
            catch (Exception e) { Log.Write("music from the game files: " + e.Message); }
            musicBusy = false;
            Send(musicWav != null ? new System.Text.Json.Nodes.JsonObject { ["t"] = "music", ["url"] = "/local/music/menu" }
                                  : new System.Text.Json.Nodes.JsonObject { ["t"] = "music", ["none"] = true });
        });
    }
}
