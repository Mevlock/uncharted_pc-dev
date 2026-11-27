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
        On("saves.load", m =>
        {
            var g = Game(m); int digit = (int?)m["digit"] ?? -1;
            if (run != null) { Toast("Close the game first: Load starts it at that game."); return; }
            string? dir; lock (gate) dir = Saves.SavedataDir(paths, ls.S, g);
            try { Saves.RequestContinue(dir!, Saves.GameNumber(g), digit); }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { Toast(e.Message, "error"); return; }
            // (Continue in the game starts at it: the game applies the request at its next start)
            Play(g, false, false);
        });
        On("saves.delete", m =>
        {
            var g = Game(m); int digit = (int?)m["digit"] ?? (int.TryParse((string?)m["ctx"], out var c) ? c : -1);
            if ((string?)m["id"] != "yes")
            {
                if ((string?)m["id"] == "no") return;
                Ask("Delete", $"Delete game {digit + 1}? It moves to the savedata-deleted folder (not erased), so it can be put back.",
                    "saves.delete", new[] { ("yes", "Delete", true), ("no", "Cancel", false) }, digit.ToString());
                pendingDeleteGame = g;
                return;
            }
            if (pendingDeleteGame != null) g = pendingDeleteGame;
            if (run != null) { Toast("Close the game first."); return; }
            string? dir; string user;
            lock (gate) { dir = Saves.SavedataDir(paths, ls.S, g); user = GameFiles.Str(ls.S, "user_dir").Trim(); }
            try { Saves.Delete(dir!, user.Length > 0 ? user : paths.UserDir, Saves.GameNumber(g), digit); Toast($"Game {digit + 1} deleted (moved to savedata-deleted).", "gold"); }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { Toast(e.Message, "error"); }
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

    string? pendingDeleteGame;

    static string Game(JsonNode m) => (string?)m["game"] is { } g && Tables.GameKeys.Contains(g) ? g : "u1";

    void SendSaves(string g)
    {
        string? dir; lock (gate) dir = Saves.SavedataDir(paths, ls.S, g);
        var arr = new JsonArray();
        if (dir != null)
            foreach (var s in Saves.Games(dir, Saves.GameNumber(g)))
                arr.Add(new JsonObject
                {
                    ["digit"] = s.Digit, ["playing"] = s.Playing, ["date"] = s.Date,
                    ["picture"] = s.Picture != null ? $"/local/save/{g}/{s.Digit}?{File.GetLastWriteTimeUtc(s.Picture).Ticks}" : null,
                    ["chapter"] = s.Checkpoint.Known ? s.Checkpoint.Chapter : null, ["chapterTitle"] = s.Checkpoint.ChapterTitle,
                    ["number"] = s.Checkpoint.Number, ["name"] = s.Checkpoint.Name, ["known"] = s.Checkpoint.Known,
                });
        Send(new JsonObject { ["t"] = "saves", ["game"] = g, ["games"] = arr, ["folder"] = dir, ["noFolder"] = dir == null });
    }

    void SendCheckpoints(string g)
    {
        string? dir; lock (gate) dir = Saves.SavedataDir(paths, ls.S, g);
        var n = Saves.GameNumber(g);
        Checkpoint? now = null;
        if (dir != null && Directory.Exists(dir))
            now = Saves.ReadCheckpoint(n, Path.Combine(dir, Saves.CampaignName(n, Saves.ActiveDigit(dir, n))));
        var arr = new JsonArray();
        foreach (var c in Saves.Checkpoints(n))
            arr.Add(new JsonObject { ["number"] = c.Number, ["chapter"] = c.Chapter, ["chapterTitle"] = c.ChapterTitle, ["name"] = c.Name, ["row"] = c.Row });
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
        if (part[0] == "save" && int.TryParse(part[2], out var digit))
        {
            string? dir; lock (gate) dir = Saves.SavedataDir(paths, ls.S, part[1]);
            var save = dir != null ? Saves.Games(dir, Saves.GameNumber(part[1])).FirstOrDefault(s => s.Digit == digit) : null;
            return save?.Picture != null ? (File.ReadAllBytes(save.Picture), "image/png") : null;
        }
        if (part[0] == "trophy" && System.Text.RegularExpressions.Regex.IsMatch(part[2], @"^(TROP\d+|ICON0)\.PNG$"))
        {
            var f = Path.Combine(Trophies.CacheFolder(paths, part[1]), part[2]);
            return File.Exists(f) ? (File.ReadAllBytes(f), "image/png") : null;
        }
        return null;
    }
}
