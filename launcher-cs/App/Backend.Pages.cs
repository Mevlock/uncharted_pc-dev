// SPDX-License-Identifier: GPL-3.0-or-later
using System.Text.Json.Nodes;
using Uncharted.Logic;

namespace Uncharted.Launcher;

/// <summary>The Saves, Checkpoints and Trophies pages (one game at a time: the pages' shared game switcher).</summary>
public sealed partial class Backend
{
    readonly Dictionary<string, TrophySet?> trophySets = new();

    void RegisterPages()
    {
        On("saves", m => SendSaves(Game(m)));
        On("saves.load", m => LoadSave(Game(m), (string?)m["kind"] ?? "game", (int?)m["digit"] ?? -1, ""));
        // The home page's Continue: the selected game's latest save (your games only, never practice saves or the
        // Undo copy), as Load does it.
        On("continue", m =>
        {
            var g = Game(m);
            string? dir; lock (gate) dir = Saves.SavedataDir(paths, ls.S, g);
            if (dir == null || Saves.Latest(dir, Saves.GameNumber(g)) is not { } latest) { Play(g, false, false); return; }
            LoadSave(g, "game", latest.Digit, " (Continue on the home page)");
        });
        On("checkpoints.play", m =>
        {
            // Play from here: straight into that checkpoint in practice mode (the campaign saves stay as they are),
            // for this start only (BB_START_CHECKPOINT = the checkpoint's task id, 8 hex digits).
            var g = Game(m); var n = Saves.GameNumber(g);
            if (GameBusy) { Toast("Close the game first."); return; }
            var c = Saves.Checkpoints(n).FirstOrDefault(x => x.Task == (uint)((long?)m["task"] ?? -1));
            if (c == null) { Toast("That checkpoint is not in this game's list.", "error"); return; }
            Play(g, false, false, into: new StartInto("BB_START_CHECKPOINT", c.Task.ToString("x8"),
                $"checkpoint #{c.Number} {c.Name} (chapter {c.Chapter} {c.ChapterTitle}, task {c.Task:x8}), practice mode"));
        });
        On("saves.delete", m =>
        {
            // ctx "<game>:<kind>:<digit>" on the answer (kind: game or practice): each answer carries its own question's
            // game, also when two questions crossed
            var ctx = ((string?)m["ctx"] ?? "").Split(':');
            var g = ctx.Length == 3 && Tables.GameKeys.Contains(ctx[0]) ? ctx[0] : Game(m);
            var kind = (string?)m["kind"] ?? (ctx.Length == 3 ? ctx[1] : "game");
            int digit = (int?)m["digit"] ?? (ctx.Length == 3 && int.TryParse(ctx[2], out var c) ? c : -1);
            var practice = kind == "practice";
            if ((string?)m["id"] != "yes")
            {
                if ((string?)m["id"] == "no") return;
                Ask("Delete", $"Delete {(practice ? "this practice save" : $"game {digit + 1}")}? It moves to the savedata-deleted folder (not erased), so it can be put back.",
                    "saves.delete", new[] { ("yes", "Delete", true), ("no", "Cancel", false) }, $"{g}:{kind}:{digit}");
                return;
            }
            if (!ClaimIdle()) { Toast("Close the game first."); return; }
            string? dir; string user;
            lock (gate) { dir = Saves.SavedataDir(paths, ls.S, g); user = GameFiles.Str(ls.S, "user_dir").Trim(); }
            try
            {
                var userDir = user.Length > 0 ? user : paths.UserDir;
                if (practice) Saves.DeletePractice(dir!, userDir, Saves.GameNumber(g), digit);
                else Saves.Delete(dir!, userDir, Saves.GameNumber(g), digit);
                Toast($"{(practice ? "The practice save" : $"Game {digit + 1}")} deleted (moved to savedata-deleted).", "gold");
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { Toast(e.Message, "error"); }
            finally { ReleaseIdle(); }
            SendSaves(g);
        });
        On("saves.import", m =>
        {
            // Another release's games of this title copied in (the collection's into a game sold on its own, or the
            // other way): the source is left as it is
            var g = Game(m); var from = (string?)m["from"] ?? "";
            if (!ClaimIdle()) { Toast("Close the game first."); return; }
            string? dir; lock (gate) dir = Saves.SavedataDir(paths, ls.S, g);
            try
            {
                if (dir == null) return;
                var (copied, noRoom) = Saves.Import(dir, from, Saves.GameNumber(g));
                Log.Write($"saves: {copied} game(s) of {g} copied from {from} into {Path.GetFileName(dir)}{(noRoom > 0 ? $", {noRoom} left out (no room)" : "")}");
                if (noRoom > 0) Toast($"{copied} saves copied; {noRoom} did not fit (10 games at most): delete some and import again.", copied > 0 ? "gold" : "error");
                else Toast(copied == 1 ? "1 save copied in. The original stays where it was." : $"{copied} saves copied in. The originals stay where they were.", "gold");
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { Toast(e.Message, "error"); }
            finally { ReleaseIdle(); }
            SendSaves(g);
        });
        On("saves.open", m =>
        {
            string? dir; lock (gate) dir = Saves.SavedataDir(paths, ls.S, Game(m));
            if (dir != null) try { OpenFolder(Directory.Exists(dir) ? dir : Path.GetDirectoryName(dir)!); } catch (Exception e) { Toast(e.Message, "error"); }
        });
        On("checkpoints", m => SendCheckpoints(Game(m)));
        On("trophies", m => SendTrophies(Game(m), (bool?)m["force"] ?? false));
        On("report", _ =>
        {
            try
            {
                string zip; lock (gate) zip = Report.Make(paths, ls.S, version, Log.FilePath ?? "", vramMib, Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory));
                Toast("The report is on your desktop: " + Path.GetFileName(zip) + ". Attach it to your report; nothing was sent.", "gold");
                OpenFolder(Path.GetDirectoryName(zip)!, zip);
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { Toast("Could not make the report: " + e.Message, "error"); }
        });
    }

    /// <summary>Load (Saves page) and Continue (home page): the save made the one the game continues at, then the game
    /// started straight into it.</summary>
    void LoadSave(string g, string kind, int digit, string how)
    {
        if (GameBusy) { Toast("Close the game first: Load starts it at that game."); return; }
        string? dir; lock (gate) dir = Saves.SavedataDir(paths, ls.S, g);
        if (dir == null) return;
        var n = Saves.GameNumber(g);
        // The request is written once the start is claimed and its checks passed (Play's `before`: one Load at a
        // time, never beside a running game) and taken back when the game then does not start, so no request waits
        // for a later, ordinary start. The game applies it at its start and, for this start only, takes the title's
        // Continue itself (BB_START_CONTINUE): straight into that save.
        string What() => kind == "undo" ? "the Undo copy" : $"{Saves.CampaignName(n, digit)} (game {digit + 1})";
        var into = new StartInto("BB_START_CONTINUE", "1", $"straight into save {What()}{how}");
        string? request = null;
        Play(g, false, false, into: into,
            before: () =>
            {
                try
                {
                    if (kind == "undo") request = Saves.RequestUndo(dir, n);
                    else
                    {
                        // a practice save first becomes one of your games (the next free number), then loads as one
                        if (kind == "practice")
                        {
                            digit = Saves.KeepPractice(dir, n, digit);
                            into.Text = $"straight into save {What()}{how}";
                            Toast($"The practice save is now game {digit + 1}.", "gold");
                        }
                        request = Saves.RequestContinue(dir, n, digit);
                    }
                }
                catch (Exception e) when (e is IOException or UnauthorizedAccessException) { SendSaves(g); throw; }
            },
            failed: () => { if (request != null) Saves.CancelRequest(dir, n, request); });
    }

    /// <summary>The home page's Continue line for the selected game: its latest save, or null (none: Play).</summary>
    JsonObject? ContinueInfo(JsonObject s, string g)
    {
        try
        {
            // (none while a game runs: its saves are not read then, SendSaves)
            var dir = Saves.SavedataDir(paths, s, g);
            if (dir == null || GameBusy || Saves.Latest(dir, Saves.GameNumber(g)) is not { } l) return null;
            var c = l.Checkpoint;
            return new JsonObject
            {
                ["game"] = g, ["digit"] = l.Digit, ["known"] = c.Known,
                ["chapter"] = c.Known ? c.Chapter : null, ["chapterTitle"] = c.ChapterTitle,
                ["date"] = l.When.ToString("yyyy-MM-dd HH:mm"),
            };
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return null; }
    }

    static string Game(JsonNode m) => (string?)m["game"] is { } g && Tables.GameKeys.Contains(g) ? g : "u1";

    void SendSaves(string g)
    {
        string? dir; lock (gate) dir = Saves.SavedataDir(paths, ls.S, g);
        savesShown = g;
        WatchSaves(dir);
        var n = Saves.GameNumber(g);
        JsonObject Item(GameSave s, string kind) => new()
        {
            ["digit"] = s.Digit, ["playing"] = s.Playing, ["date"] = s.Date, ["new"] = s.New,
            ["picture"] = s.Picture != null ? $"/local/save/{g}/{(kind == "game" ? "" : kind[0])}{s.Digit}?{File.GetLastWriteTimeUtc(s.Picture).Ticks}" : null,
            ["chapter"] = s.Checkpoint.Known ? s.Checkpoint.Chapter : null, ["chapterTitle"] = s.Checkpoint.ChapterTitle,
            ["number"] = s.Checkpoint.Number, ["name"] = s.Checkpoint.Name, ["known"] = s.Checkpoint.Known,
        };
        var games = new JsonArray(); var practice = new JsonArray(); JsonObject? undo = null;
        // While a game of this installation runs (this window's, another launcher's, a shortcut's --play) its save files
        // are not read: the game writes them then, and the page can do nothing with them until it is closed (Load and
        // Delete wait for that). The page is brought up to date when this window's game exits.
        if (GameBusy)
        {
            Send(new JsonObject { ["t"] = "saves", ["game"] = g, ["running"] = true, ["games"] = games, ["practice"] = practice, ["undo"] = null, ["folder"] = dir, ["noFolder"] = dir == null });
            return;
        }
        if (dir != null)
        {
            foreach (var s in Saves.Games(dir, n)) games.Add(Item(s, "game"));
            foreach (var s in Saves.Practice(dir, n)) practice.Add(Item(s, "practice"));
            if (Saves.Undo(dir, n) is { } u) undo = Item(u, "undo");
        }
        // (other releases' games of this title that can be copied in: the collection's and the games sold on their own
        // keep their saves in folders of their own)
        var import = new JsonArray();
        if (dir != null)
            foreach (var (title, count) in Saves.ImportSources(dir, n))
                import.Add(new JsonObject { ["title"] = title, ["count"] = count, ["collection"] = Tables.Strings("collection_title_ids").Contains(title) });
        Send(new JsonObject { ["t"] = "saves", ["game"] = g, ["games"] = games, ["practice"] = practice, ["undo"] = undo, ["folder"] = dir, ["noFolder"] = dir == null, ["import"] = import });
    }

    // Live: the saves folder watched (its .backups beside it too) while the Saves page has been asked for, so a save made
    // meanwhile shows without a restart; 1 s of quiet first. Off while the game runs (nothing is read then; the page
    // is refreshed once when it exits).
    string? savesShown, watchedRoot;
    FileSystemWatcher? savesWatcher;
    CancellationTokenSource? savesDebounce;

    void WatchSaves(string? savedata)
    {
        var root = savedata != null ? Path.GetDirectoryName(savedata) : null;   // <saves>/savedata/1: the title's folder and its .backups
        lock (gate)
        {
            if (root == watchedRoot && savesWatcher != null) { savesWatcher.EnableRaisingEvents = run == null; return; }
            savesWatcher?.Dispose(); savesWatcher = null; watchedRoot = root;
            if (root == null || !Directory.Exists(root)) return;
            try
            {
                var w = new FileSystemWatcher(root) { IncludeSubdirectories = true, NotifyFilter = NotifyFilters.FileName | NotifyFilters.DirectoryName | NotifyFilters.LastWrite };
                FileSystemEventHandler h = (_, _) => SavesChanged();
                w.Changed += h; w.Created += h; w.Deleted += h; w.Renamed += (_, _) => SavesChanged();
                w.EnableRaisingEvents = run == null;
                savesWatcher = w;
            }
            catch (Exception e) when (e is IOException or ArgumentException or UnauthorizedAccessException) { Log.Write("saves: not watched: " + e.Message); }
        }
    }

    void SavesChanged()
    {
        var cts = new CancellationTokenSource();
        Interlocked.Exchange(ref savesDebounce, cts)?.Cancel();
        Task.Delay(1000, cts.Token).ContinueWith(t =>
        {
            if (t.IsCanceled || run != null) return;
            if (savesShown is { } g) SendSaves(g);
            // (the home page's Continue line only: a full state would also clear the one-shot status line, e.g. what
            // the game's exit said, a second after it)
            JsonObject st; lock (gate) st = (JsonObject)ls.S.DeepClone();
            var start = GameFiles.Str(st, "start") is { } k && Tables.GameKeys.Contains(k) ? k : "u1";
            Send(new JsonObject { ["t"] = "cont", ["cont"] = ContinueInfo(st, start) });
        }, TaskScheduler.Default);
    }

    /// <summary>The game started (watching off) or exited (on again, and the page brought up to date).</summary>
    void SavesWhileRunning(bool running)
    {
        lock (gate) if (savesWatcher != null) try { savesWatcher.EnableRaisingEvents = !running; } catch (Exception) { }
        if (!running) SavesChanged();
    }

    void SendCheckpoints(string g)
    {
        string? dir; lock (gate) dir = Saves.SavedataDir(paths, ls.S, g);
        var n = Saves.GameNumber(g);
        Checkpoint? now = null;
        // (the save in play is not read while a game runs: SendSaves)
        if (dir != null && Directory.Exists(dir) && !GameBusy)
            now = Saves.ReadCheckpoint(n, Path.Combine(dir, Saves.CampaignName(n, Saves.ActiveDigit(dir, n))));
        var arr = new JsonArray();
        foreach (var c in Saves.Checkpoints(n))
            arr.Add(new JsonObject { ["number"] = c.Number, ["chapter"] = c.Chapter, ["chapterTitle"] = c.ChapterTitle, ["name"] = c.Name, ["row"] = c.Row, ["task"] = c.Task });
        Send(new JsonObject
        {
            ["t"] = "checkpoints", ["game"] = g, ["list"] = arr, ["nowRow"] = now is { Known: true } ? now.Row : null,
            ["nowName"] = now is { Known: true } ? $"Chapter {now.Chapter} · {now.ChapterTitle}" + (now.Number > 0 ? $" · checkpoint {now.Number}" : "") : null,
        });
    }

    void SendTrophies(string g, bool force)
    {
        TrophySet? set;
        string user;
        lock (gate)
        {
            if (force || !trophySets.TryGetValue(g, out set)) trophySets[g] = set = Trophies.Load(paths, ls.S, g);
            var u = GameFiles.Str(ls.S, "user_dir").Trim(); user = u.Length > 0 ? u : paths.UserDir;
        }
        if (set == null) { Send(new JsonObject { ["t"] = "trophies", ["game"] = g, ["none"] = true }); return; }
        var unlocked = Trophies.Unlocks(user, set.NpCommId);
        var arr = new JsonArray();
        foreach (var t in set.Trophies)
        {
            unlocked.TryGetValue(t.Id, out var when);
            arr.Add(new JsonObject
            {
                ["id"] = t.Id, ["grade"] = t.Grade, ["hidden"] = t.Hidden, ["name"] = t.Name, ["detail"] = t.Detail,
                ["when"] = unlocked.ContainsKey(t.Id) ? DateTimeOffset.FromUnixTimeSeconds(when).LocalDateTime.ToString("dd MMM yyyy") : null,
                ["icon"] = $"/local/trophy/{g}/TROP{t.Id:000}.PNG",
            });
        }
        Send(new JsonObject { ["t"] = "trophies", ["game"] = g, ["title"] = set.Title, ["list"] = arr });
    }

    /// <summary>local/save/&lt;game&gt;/&lt;digit&gt; and local/trophy/&lt;game&gt;/&lt;file&gt; for the pages' pictures.</summary>
    (byte[] data, string mime)? PagePicture(string name)
    {
        var part = name.Split('/');
        if (part.Length != 3 || !Tables.GameKeys.Contains(part[1])) return null;
        // save/<game>/<digit> (your games), p<digit> (practice), u<digit> (the Undo copy)
        var kind = part[2].Length > 0 && char.IsAsciiLetter(part[2][0]) ? part[2][0] : 'g';
        if (part[0] == "save" && int.TryParse(kind == 'g' ? part[2] : part[2][1..], out var digit))
        {
            string? dir; lock (gate) dir = Saves.SavedataDir(paths, ls.S, part[1]);
            if (dir == null || GameBusy) return null;   // (the game's files are not read while it runs: SendSaves)
            var n = Saves.GameNumber(part[1]);
            var save = kind == 'p' ? Saves.Practice(dir, n).FirstOrDefault(s => s.Digit == digit)
                     : kind == 'u' ? Saves.Undo(dir, n)
                     : Saves.Games(dir, n).FirstOrDefault(s => s.Digit == digit);
            return save?.Picture != null ? (Saves.ReadAllShared(save.Picture), "image/png") : null;
        }
        if (part[0] == "trophy" && System.Text.RegularExpressions.Regex.IsMatch(part[2], @"^(TROP\d+|ICON0)\.PNG$"))
        {
            var f = Path.Combine(Trophies.CacheFolder(paths, part[1]), part[2]);
            return File.Exists(f) ? (Saves.ReadAllShared(f), "image/png") : null;
        }
        return null;
    }
}
