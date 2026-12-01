// SPDX-License-Identifier: GPL-3.0-or-later
// The launcher's Saves and Checkpoints pages, on the same files as the in-game menu's (gpu/shim/bbport_saves.cpp):
// the campaign saves SAVEDATA0<game><digit> in <saves>/savedata/1/<title id>, the one in play (active.txt in
// <savedata>.backups/u<game>, else the newest), each save's checkpoint (the Blowfish-encrypted task id at 0xc + 0x9a8
// of USR-DATA, looked up in the checkpoint table), Load (pending-load-u<game>.txt "u<game> continue <save>", applied by
// the game at its next start) and Delete (moved to savedata-deleted, never erased). Also the saves the game keeps beside
// them in <savedata>.backups/u<game>: the practice saves (practice/: the game saves there while practice mode is on,
// a New save included) and the Undo copy (overwrite/: the save a New save or a load replaced).
// The game's files are read with read, write and delete sharing (OpenShared): a launcher handle with read sharing only
// made the game's save commit (a rename over the file) and its in-place fallback fail, so a checkpoint save was lost.
using System.Text;
using System.Text.Json.Nodes;

namespace Uncharted.Logic;

public sealed record Checkpoint(uint Task, bool Known, int Row, int Number, int Chapter, string ChapterTitle, string Name);
public sealed record GameSave(int Digit, bool Playing, Checkpoint Checkpoint, string Date, string? Picture, bool New = false, DateTime When = default);

public static class Saves
{
    static readonly byte[] SaveKey = { 0x28, 0x53, 0x48, 0x5b, 0x40, 0x32, 0x3e, 0x72, 0x36, 0x32, 0x25, 0x35, 0x2b, 0x51, 0x4b, 0x70, 0x79, 0x7c, 0x67, 0x36 };
    const int TaskOffset = 0xc + 0x9a8;
    static Blowfish.Key? key;

    public static int GameNumber(string key) => key switch { "u1" => 1, "u2" => 2, "u3" => 3, _ => 0 };

    /// <summary>A file the game writes, opened for reading without standing in the game's way: the game may write it,
    /// replace it (a rename over it) or delete it while it is open here.</summary>
    public static FileStream OpenShared(string path) =>
        new(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);

    /// <summary>A whole file the game writes (OpenShared).</summary>
    public static byte[] ReadAllShared(string path)
    {
        using var f = OpenShared(path);
        using var m = new MemoryStream();
        f.CopyTo(m);
        return m.ToArray();
    }

    /// <summary>A text file the game writes (OpenShared; UTF-8, a byte order mark skipped).</summary>
    public static string ReadTextShared(string path)
    {
        using var r = new StreamReader(OpenShared(path), new UTF8Encoding(false), true);
        return r.ReadToEnd();
    }

    /// <summary>&lt;saves&gt;/savedata/1/&lt;title id&gt; of a game, or null without a game folder. Always a folder of
    /// its own right inside savedata/1 (the id is one folder name, GameFiles.Info): Load, Delete and Keep never write
    /// anywhere else.</summary>
    public static string? SavedataDir(Paths p, JsonObject s, string game)
    {
        var info = GameFiles.Info(GameFiles.GameFolder(s, game));
        if (info == null) return null;
        var user = GameFiles.Str(s, "user_dir").Trim();
        var root = Path.GetFullPath(Path.Combine(user.Length > 0 ? user : p.UserDir, "savedata", "1"));
        var dir = Path.GetFullPath(Path.Combine(root, info.Id));
        return string.Equals(Path.GetDirectoryName(dir), root.TrimEnd('\\', '/'), StringComparison.OrdinalIgnoreCase) ? dir : null;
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
            using var f = OpenShared(Path.Combine(saveDir, "USR-DATA"));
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
            var text = ReadTextShared(Path.Combine(Backups(savedata, g), "active.txt")).Trim();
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
    public static List<GameSave> Games(string savedata, int g) => Read(savedata, g, ActiveDigit(savedata, g));

    static GameSave? ReadOne(string folder, int g, int d, int active)
    {
        var name = CampaignName(g, d);
        var dir = Path.Combine(folder, name);
        if (!File.Exists(Path.Combine(dir, "USR-DATA"))) return null;
        var meta = Path.Combine(folder, name + ".sce_sys");
        var param = Path.Combine(meta, "param.bin");
        var when = File.Exists(param) ? File.GetLastWriteTime(param) : File.GetLastWriteTime(Path.Combine(dir, "USR-DATA"));
        var date = File.Exists(param) ? when.ToString("yyyy-MM-dd HH:mm") : "";
        var picture = new[] { "thumb.png", "icon0.png" }.Select(n => Path.Combine(meta, n)).FirstOrDefault(f => File.Exists(f) && new FileInfo(f).Length > 0);
        return new GameSave(d, d == active, ReadCheckpoint(g, dir) ?? new Checkpoint(0, false, -1, 0, 0, "", ""), date, picture, false, when);
    }

    static List<GameSave> Read(string folder, int g, int active)
    {
        var list = new List<GameSave>();
        if (!Directory.Exists(folder)) return list;
        for (int d = 0; d <= 9; d++) if (ReadOne(folder, g, d, active) is { } s) list.Add(s);
        return list;
    }

    /// <summary>The home page's Continue: the most recently saved of your games (by the save's own time, param.bin);
    /// practice saves and the Undo copy never count. Null when the game has none.</summary>
    public static GameSave? Latest(string savedata, int g) =>
        Games(savedata, g).OrderByDescending(s => s.When).FirstOrDefault();

    public static string PracticeDir(string savedata, int g) => Path.Combine(Backups(savedata, g), "practice");

    /// <summary>The practice saves that hold something of their own: a New save made in practice mode, or a game played
    /// on there (the unchanged copies practice mode starts with are left out).</summary>
    public static List<GameSave> Practice(string savedata, int g)
    {
        var practice = PracticeDir(savedata, g);
        var list = new List<GameSave>();
        foreach (var s in Read(practice, g, -1))
        {
            var main = Path.Combine(savedata, CampaignName(g, s.Digit), "USR-DATA");
            if (File.Exists(main) && SameBytes(main, Path.Combine(practice, CampaignName(g, s.Digit), "USR-DATA"))) continue;
            list.Add(s with { New = !File.Exists(main) });
        }
        return list;
    }

    static bool SameBytes(string a, string b)
    {
        try { return new FileInfo(a).Length == new FileInfo(b).Length && ReadAllShared(a).AsSpan().SequenceEqual(ReadAllShared(b)); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return false; }
    }

    public static string UndoDir(string savedata, int g) => Path.Combine(Backups(savedata, g), "overwrite");

    /// <summary>The Undo copy (overwrite/name.txt names it, saved.txt says when), or null.</summary>
    public static GameSave? Undo(string savedata, int g)
    {
        var dir = UndoDir(savedata, g);
        try
        {
            var file = Path.Combine(dir, "name.txt");
            if (!File.Exists(file)) return null;
            var name = ReadTextShared(file).Trim();
            var prefix = CampaignName(g, 0)[..^1];
            int d = name.Length == prefix.Length + 1 && name.StartsWith(prefix) && char.IsAsciiDigit(name[^1]) ? name[^1] - '0' : -1;
            if (d < 0 || ReadOne(dir, g, d, -1) is not { } s) return null;
            var saved = Path.Combine(dir, "saved.txt");
            return File.Exists(saved) && ReadTextShared(saved).Split('\n').FirstOrDefault()?.Trim() is { Length: > 0 } when ? s with { Date = when } : s;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return null; }
    }

    /// <summary>Load of the Undo copy: the game puts it back at its next start (the save it replaces becomes the next Undo).
    /// Returns the request written (CancelRequest takes it back).</summary>
    public static string RequestUndo(string savedata, int g)
    {
        if (Undo(savedata, g) == null) throw new IOException("There is nothing to undo.");
        return WriteRequest(savedata, g, $"u{g} undo\n");
    }

    /// <summary>The request file of one game (bbport_saves.cpp PendingFile): one per game, so a request for one game
    /// never replaces another's.</summary>
    public static string RequestFile(string savedata, int g) => Path.Combine(savedata + ".backups", $"pending-load-u{g}.txt");

    /// <summary>The one request file of older releases, for all three games (its line starts with the game's "u&lt;n&gt;").</summary>
    public static string LegacyRequestFile(string savedata) => Path.Combine(savedata + ".backups", "pending-load.txt");

    static string WriteRequest(string savedata, int g, string text)
    {
        // Through a flushed temporary file and a rename: a crash or a power cut never leaves half a request.
        Store.WriteAtomic(RequestFile(savedata, g), text);
        // An older release's request for this game is replaced by this one (as a new Load replaced it then); one for
        // another game stays for that game.
        var legacy = LegacyRequestFile(savedata);
        try { if (File.Exists(legacy) && ReadTextShared(legacy).StartsWith($"u{g} ")) File.Delete(legacy); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        return text;
    }

    /// <summary>A Load request taken back (the game it was for did not start): removed while it is still that request,
    /// so a later ordinary start does not apply it. (Only the game's own file: WriteRequest never writes the legacy one.)</summary>
    public static void CancelRequest(string savedata, int g, string request)
    {
        var file = RequestFile(savedata, g);
        try { if (File.Exists(file) && ReadTextShared(file) == request) File.Delete(file); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
    }

    /// <summary>A practice save made one of your games (the next free number, as the game's Keep this progress), while
    /// the game is not running: copied beside the saves first, then renamed into place, and only then taken out of the
    /// practice folder (the other practice saves stay). Returns the new game's digit.</summary>
    public static int KeepPractice(string savedata, int g, int digit)
    {
        var from = CampaignName(g, digit);
        var practice = PracticeDir(savedata, g);
        if (!File.Exists(Path.Combine(practice, from, "USR-DATA"))) throw new IOException("That practice save is not there any more.");
        int to = Enumerable.Range(0, 10).Where(d => !Directory.Exists(Path.Combine(savedata, CampaignName(g, d))) &&
                                                    !Directory.Exists(Path.Combine(savedata, CampaignName(g, d) + ".sce_sys"))).DefaultIfEmpty(-1).First();
        if (to < 0) throw new IOException("There is no room for another game: delete one first.");
        var toName = CampaignName(g, to);
        Directory.CreateDirectory(savedata);
        var made = new List<string>();
        try
        {
            foreach (var suffix in new[] { "", ".sce_sys" })
            {
                var src = Path.Combine(practice, from + suffix);
                if (!Directory.Exists(src)) continue;
                var temp = Path.Combine(savedata, toName + suffix + ".bbkeep");
                if (Directory.Exists(temp)) Directory.Delete(temp, true);
                CopyDir(src, temp); made.Add(temp);
            }
            for (int i = 0; i < made.Count; i++)
            {
                var dest = made[i][..^".bbkeep".Length];
                Directory.Move(made[i], dest); made[i] = dest;
            }
        }
        catch
        {
            foreach (var d in made) try { Directory.Delete(d, true); } catch { }
            throw;
        }
        // (a new game shows the game's icon until it is saved by hand, as with the game's own Keep this progress)
        try { File.Delete(Path.Combine(savedata, toName + ".sce_sys", "thumb.png")); } catch (IOException) { }
        foreach (var suffix in new[] { "", ".sce_sys" })
            try { if (Directory.Exists(Path.Combine(practice, from + suffix))) Directory.Delete(Path.Combine(practice, from + suffix), true); } catch (IOException) { }
        return to;
    }

    /// <summary>Other releases' save folders beside this one (savedata/1/&lt;title id&gt;: the collection and the games sold
    /// on their own keep their saves apart, in the same format) that have games of this title: {title id: their count}.
    /// Saves already copied here (the same USR-DATA) are not counted.</summary>
    public static Dictionary<string, int> ImportSources(string savedata, int g)
    {
        var found = new Dictionary<string, int>();
        var parent = Path.GetDirectoryName(savedata);
        if (parent == null || !Directory.Exists(parent)) return found;
        var own = Path.GetFileName(savedata);
        var have = Fingerprints(savedata, g);
        foreach (var dir in Directory.GetDirectories(parent).OrderBy(x => x, StringComparer.Ordinal))
        {
            var title = Path.GetFileName(dir);
            if (title == own || !GameFiles.IsTitleId(title)) continue;
            int n = ImportCandidates(dir, g, have).Count;
            if (n > 0) found[title] = n;
        }
        return found;
    }

    static string? Fingerprint(string usrData)
    {
        try { return File.Exists(usrData) ? Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(ReadAllShared(usrData))) : null; }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return null; }
    }

    static HashSet<string> Fingerprints(string savedata, int g) =>
        Enumerable.Range(0, 10).Select(d => Fingerprint(Path.Combine(savedata, CampaignName(g, d), "USR-DATA"))).OfType<string>().ToHashSet();

    static List<int> ImportCandidates(string from, int g, HashSet<string> have) =>
        Enumerable.Range(0, 10).Where(d => Fingerprint(Path.Combine(from, CampaignName(g, d), "USR-DATA")) is { } f && !have.Contains(f)).ToList();

    /// <summary>The games of this title from another release's save folder COPIED in (the source stays as it is), each
    /// to the next free number, as KeepPractice: beside the saves first, then renamed into place. A save already here
    /// is skipped. Returns (copied, left out for want of room).</summary>
    public static (int Copied, int NoRoom) Import(string savedata, string fromTitle, int g)
    {
        var parent = Path.GetDirectoryName(savedata) ?? throw new IOException("No saves folder.");
        if (!GameFiles.IsTitleId(fromTitle)) throw new IOException("Not a release's save folder: " + fromTitle);
        var from = Path.Combine(parent, fromTitle);
        if (Path.GetFullPath(from) == Path.GetFullPath(savedata)) throw new IOException("That is this release's own folder.");
        Directory.CreateDirectory(savedata);
        int copied = 0, noRoom = 0;
        foreach (var d in ImportCandidates(from, g, Fingerprints(savedata, g)))
        {
            int to = Enumerable.Range(0, 10).Where(x => !Directory.Exists(Path.Combine(savedata, CampaignName(g, x))) &&
                                                        !Directory.Exists(Path.Combine(savedata, CampaignName(g, x) + ".sce_sys"))).DefaultIfEmpty(-1).First();
            if (to < 0) { noRoom++; continue; }
            var made = new List<string>();
            try
            {
                foreach (var suffix in new[] { "", ".sce_sys" })
                {
                    var src = Path.Combine(from, CampaignName(g, d) + suffix);
                    if (!Directory.Exists(src)) continue;
                    var temp = Path.Combine(savedata, CampaignName(g, to) + suffix + ".bbimport");
                    if (Directory.Exists(temp)) Directory.Delete(temp, true);
                    CopyDir(src, temp); made.Add(temp);
                }
                for (int i = 0; i < made.Count; i++)
                {
                    var dest = made[i][..^".bbimport".Length];
                    Directory.Move(made[i], dest); made[i] = dest;
                }
            }
            catch
            {
                foreach (var x in made) try { Directory.Delete(x, true); } catch { }
                throw;
            }
            copied++;
        }
        return (copied, noRoom);
    }

    /// <summary>A folder copied, each file flushed to the disk (its times kept): after a power cut the copy never has
    /// zeroed files while its source is already gone.</summary>
    static void CopyDir(string from, string to)
    {
        Directory.CreateDirectory(to);
        foreach (var f in Directory.GetFiles(from))
        {
            var dest = Path.Combine(to, Path.GetFileName(f));
            File.Copy(f, dest);
            // (FlushFileBuffers through a handle of our own: the data CopyFile wrote reaches the disk; nothing is
            // written, so the time File.Copy kept stays)
            using var h = new FileStream(dest, FileMode.Open, FileAccess.Write, FileShare.Read);
            h.Flush(true);
        }
        foreach (var d in Directory.GetDirectories(from)) CopyDir(d, Path.Combine(to, Path.GetFileName(d)));
    }

    /// <summary>A practice save moved to savedata-deleted (never erased). Returns where it went.</summary>
    public static string DeletePractice(string savedata, string userDir, int g, int digit)
    {
        var name = CampaignName(g, digit);
        var host = Path.Combine(PracticeDir(savedata, g), name);
        if (!Directory.Exists(host)) throw new IOException("That practice save is not there any more.");
        var trash = Path.Combine(userDir, "savedata-deleted", "1", Path.GetFileName(savedata), $"practice-{name}-{DateTime.Now:yyyyMMdd-HHmmss}");
        Directory.CreateDirectory(trash);
        Directory.Move(host, Path.Combine(trash, name));
        try { if (Directory.Exists(host + ".sce_sys")) Directory.Move(host + ".sce_sys", Path.Combine(trash, name + ".sce_sys")); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            try { Directory.Move(Path.Combine(trash, name), host); Directory.Delete(trash); } catch (Exception) { }
            throw;
        }
        return trash;
    }

    /// <summary>Load: the save is made the one Continue starts at the game's next start (as the in-game Load). Returns the
    /// request written (CancelRequest takes it back).</summary>
    public static string RequestContinue(string savedata, int g, int digit)
    {
        if (!File.Exists(Path.Combine(savedata, CampaignName(g, digit), "USR-DATA"))) throw new IOException("That game is not there any more.");
        return WriteRequest(savedata, g, $"u{g} continue {CampaignName(g, digit)}\n");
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
        // (both or neither: a .sce_sys left alone would keep the slot taken for Keep this progress)
        try { if (Directory.Exists(meta)) Directory.Move(meta, Path.Combine(trash, name + ".sce_sys")); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            try { Directory.Move(Path.Combine(trash, name), host); Directory.Delete(trash); } catch (Exception) { }
            throw;
        }
        var backup = Path.Combine(savedata + ".backups", "auto", name);
        if (Directory.Exists(backup)) try { Directory.Move(backup, Path.Combine(trash, "backup")); } catch (IOException) { }
        return trash;
    }
}
