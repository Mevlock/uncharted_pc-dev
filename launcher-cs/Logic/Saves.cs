// SPDX-License-Identifier: GPL-3.0-or-later
// The launcher's Saves and Checkpoints pages, on the same files as the in-game menu's (gpu/shim/bbport_saves.cpp):
// the campaign saves SAVEDATA0<game><digit> in <saves>/savedata/1/<title id>, the one in play (active.txt in
// <savedata>.backups/u<game>, else the newest), each save's checkpoint (the Blowfish-encrypted task id at 0xc + 0x9a8
// of USR-DATA, looked up in the checkpoint table), Load (pending-load.txt "u<game> continue <save>", applied by the
// game at its next start) and Delete (moved to savedata-deleted, never erased).
using System.Text.Json.Nodes;

namespace Uncharted.Logic;

public sealed record Checkpoint(uint Task, bool Known, int Row, int Number, int Chapter, string ChapterTitle, string Name);
public sealed record GameSave(int Digit, bool Playing, Checkpoint Checkpoint, string Date, string? Picture);

public static class Saves
{
    static readonly byte[] SaveKey = { 0x28, 0x53, 0x48, 0x5b, 0x40, 0x32, 0x3e, 0x72, 0x36, 0x32, 0x25, 0x35, 0x2b, 0x51, 0x4b, 0x70, 0x79, 0x7c, 0x67, 0x36 };
    const int TaskOffset = 0xc + 0x9a8;
    static Blowfish.Key? key;

    public static int GameNumber(string key) => key switch { "u1" => 1, "u2" => 2, "u3" => 3, _ => 0 };

    /// <summary>&lt;saves&gt;/savedata/1/&lt;title id&gt; of a game, or null without a game folder.</summary>
    public static string? SavedataDir(Paths p, JsonObject s, string game)
    {
        var info = GameFiles.Info(GameFiles.GameFolder(s, game));
        if (info == null) return null;
        var user = GameFiles.Str(s, "user_dir").Trim();
        return Path.Combine(user.Length > 0 ? user : p.UserDir, "savedata", "1", info.Id);
    }

    static string Backups(string savedata, int g) => Path.Combine(savedata + ".backups", "u" + g);
    public static string CampaignName(int g, int digit) => $"SAVEDATA0{g}{digit}";

    static readonly Dictionary<int, List<Checkpoint>> tables = new();

    /// <summary>The game's tasks in game order (bbport_checkpoints.inc via launcher_tables.json).</summary>
    public static List<Checkpoint> Tasks(int g)
    {
        lock (tables)
        {
            if (tables.TryGetValue(g, out var t)) return t;
            var rows = Tables.Launcher["checkpoints"]!.AsArray().Where(r => (int)r![0]! == g).ToList();
            t = rows.Select((r, i) => new Checkpoint((uint)(long)r![1]!, true, i, (int)r[2]!, (int)r[3]!, (string)r[4]!, (string)r[5]!)).ToList();
            return tables[g] = t;
        }
    }

    /// <summary>The playable checkpoints in game order (the in-game Checkpoints page's list).</summary>
    public static List<Checkpoint> Checkpoints(int g)
    {
        var hidden = Tables.Launcher["hidden_tasks"]!.AsArray().Where(h => (int)h![0]! == g).Select(h => (uint)(long)h![1]!).ToHashSet();
        return Tasks(g).Where(c => c.Number > 0 && !hidden.Contains(c.Task)).ToList();
    }

    public static Checkpoint Lookup(int g, uint task) =>
        Tasks(g).FirstOrDefault(c => c.Task == task) ?? new Checkpoint(task, false, -1, 0, 0, "", "");

    /// <summary>The checkpoint a campaign save is at, or null when its file cannot be read.</summary>
    public static Checkpoint? ReadCheckpoint(int g, string saveDir)
    {
        var block = new byte[8];
        try
        {
            using var f = File.OpenRead(Path.Combine(saveDir, "USR-DATA"));
            if (f.Length < TaskOffset + 8) return null;
            f.Seek(TaskOffset, SeekOrigin.Begin);
            if (f.ReadAtLeast(block, 8, false) < 8) return null;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return null; }
        key ??= Blowfish.Schedule(SaveKey);
        // The save keeps little-endian words; Blowfish works on big-endian ones (the overlay swaps them the same way).
        uint l = BitConverter.ToUInt32(block, 0), r = BitConverter.ToUInt32(block, 4);
        Blowfish.Decrypt(key, ref l, ref r);
        return Lookup(g, l);
    }

    /// <summary>The digit of the save the game plays on (active.txt, else the newest, else 0).</summary>
    public static int ActiveDigit(string savedata, int g)
    {
        try
        {
            var text = File.ReadAllText(Path.Combine(Backups(savedata, g), "active.txt")).Trim();
            if (int.TryParse(text.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries).FirstOrDefault(), out var d) && d is >= 0 and <= 9) return d;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        int best = 0; DateTime newest = DateTime.MinValue;
        for (int i = 0; i <= 9; i++)
        {
            var f = Path.Combine(savedata, CampaignName(g, i), "USR-DATA");
            if (File.Exists(f) && File.GetLastWriteTimeUtc(f) > newest) { newest = File.GetLastWriteTimeUtc(f); best = i; }
        }
        return best;
    }

    /// <summary>Your games of one title (as in the game's own lists).</summary>
    public static List<GameSave> Games(string savedata, int g)
    {
        var list = new List<GameSave>();
        if (!Directory.Exists(savedata)) return list;
        var active = ActiveDigit(savedata, g);
        for (int d = 0; d <= 9; d++)
        {
            var name = CampaignName(g, d);
            var dir = Path.Combine(savedata, name);
            if (!File.Exists(Path.Combine(dir, "USR-DATA"))) continue;
            var meta = Path.Combine(savedata, name + ".sce_sys");
            var param = Path.Combine(meta, "param.bin");
            var date = File.Exists(param) ? File.GetLastWriteTime(param).ToString("yyyy-MM-dd HH:mm") : "";
            var picture = new[] { "thumb.png", "icon0.png" }.Select(n => Path.Combine(meta, n)).FirstOrDefault(f => File.Exists(f) && new FileInfo(f).Length > 0);
            list.Add(new GameSave(d, d == active, ReadCheckpoint(g, dir) ?? new Checkpoint(0, false, -1, 0, 0, "", ""), date, picture));
        }
        return list;
    }

    /// <summary>Load: the save is made the one Continue starts at the game's next start (as the in-game Load).</summary>
    public static void RequestContinue(string savedata, int g, int digit)
    {
        if (!File.Exists(Path.Combine(savedata, CampaignName(g, digit), "USR-DATA"))) throw new IOException("That game is not there any more.");
        var file = Path.Combine(savedata + ".backups", "pending-load.txt");
        Directory.CreateDirectory(Path.GetDirectoryName(file)!);
        File.WriteAllText(file, $"u{g} continue {CampaignName(g, digit)}\n");
    }

    /// <summary>Delete: the save moves to &lt;saves&gt;/savedata-deleted/1/&lt;title&gt;/&lt;dir&gt;-&lt;time&gt; (never erased);
    /// the game in play is never deleted. Returns where it went.</summary>
    public static string Delete(string savedata, string userDir, int g, int digit)
    {
        if (digit == ActiveDigit(savedata, g)) throw new IOException("The game you are playing is not deleted.");
        var name = CampaignName(g, digit);
        var host = Path.Combine(savedata, name);
        if (!Directory.Exists(host)) throw new IOException("That game is not there any more.");
        var title = Path.GetFileName(savedata);
        var trash = Path.Combine(userDir, "savedata-deleted", "1", title, $"{name}-{DateTime.Now:yyyyMMdd-HHmmss}");
        Directory.CreateDirectory(trash);
        Directory.Move(host, Path.Combine(trash, name));
        var meta = host + ".sce_sys";
        if (Directory.Exists(meta)) Directory.Move(meta, Path.Combine(trash, name + ".sce_sys"));
        var backup = Path.Combine(savedata + ".backups", "auto", name);
        if (Directory.Exists(backup)) try { Directory.Move(backup, Path.Combine(trash, "backup")); } catch (IOException) { }
        return trash;
    }
}
