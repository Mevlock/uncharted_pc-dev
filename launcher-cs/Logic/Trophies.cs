// SPDX-License-Identifier: GPL-3.0-or-later
// Port of scripts/trophies.py: the trophy lists read from the game's own trophy packs (sce_sys/trophy/trophy0N.trp,
// ESFM texts AES-128-CBC encrypted with a key made from the set's NP communication id), cached in the same
// trophies.txt the runtime and run.py read (<data>/out/<exe stem>/trophy), and the unlocks the game logs in
// <saves>/trophy/<NPWR id>.log.
using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using System.Xml.Linq;

namespace Uncharted.Logic;

public sealed record Trophy(int Id, string Grade, bool Hidden, string Name, string Detail);
public sealed record TrophySet(string NpCommId, string Title, string Detail, List<Trophy> Trophies, string Folder);

public static class Trophies
{
    static readonly byte[] TrophyKey = Convert.FromHexString("21F41A6BAD8A1D3ECA7AD586C101B7A9");
    static readonly Dictionary<string, (string Trp, string Id)> Packs = new()
    {
        ["u1"] = ("trophy01.trp", "NPWR09798_00"), ["u2"] = ("trophy02.trp", "NPWR09799_00"), ["u3"] = ("trophy03.trp", "NPWR09801_00"),
    };
    const int Format = 3;   // as trophies.py FORMAT (3: the end line)
    const uint TrpMagic = 0xDCA24D00;
    public static readonly Dictionary<string, string> GradeNames = new() { ["P"] = "Platinum", ["G"] = "Gold", ["S"] = "Silver", ["B"] = "Bronze" };

    static byte[] EcbEncrypt(byte[] key, byte[] block)
    {
        using var aes = Aes.Create(); aes.Key = key;
        return aes.EncryptEcb(block, PaddingMode.None);
    }

    static byte[] TitleKey(string npcommid)
    {
        var block = new byte[16]; Encoding.ASCII.GetBytes(npcommid).AsSpan(0, Math.Min(16, npcommid.Length)).CopyTo(block);
        return EcbEncrypt(TrophyKey, block);
    }

    /// <summary>{entry name: bytes} of a .trp file (scripts/trophies.py read_trp). A corrupt or edited header (an entry
    /// size below the 52 bytes an entry has, more entries than the file holds, offsets past its end) is an
    /// InvalidDataException, never a loop or a read outside the file.</summary>
    public static Dictionary<string, byte[]> ReadTrp(string path) => ReadTrp(File.ReadAllBytes(path), path);

    public static Dictionary<string, byte[]> ReadTrp(byte[] data, string path)
    {
        uint BE32(int at) => (uint)(data[at] << 24 | data[at + 1] << 16 | data[at + 2] << 8 | data[at + 3]);
        ulong BE64(int at) => (ulong)BE32(at) << 32 | BE32(at + 4);
        if (data.Length < 0x60 || BE32(0) != TrpMagic) throw new InvalidDataException($"{path}: not a trophy pack");
        uint count = BE32(16), size = BE32(20);
        if (size < 52 || count > (uint)((data.Length - 0x60) / size)) throw new InvalidDataException($"{path}: a broken trophy pack ({count} entries of {size} bytes)");
        var entries = new Dictionary<string, byte[]>();
        for (long i = 0; i < count; i++)
        {
            int at = (int)(0x60 + i * size);
            var nameBytes = data.AsSpan(at, 32); int z = nameBytes.IndexOf((byte)0);
            var name = Encoding.ASCII.GetString(z < 0 ? nameBytes : nameBytes[..z]);
            ulong offset = BE64(at + 32), length = BE64(at + 40);
            if (offset <= (ulong)data.Length && length <= (ulong)data.Length - offset) entries[name] = data.AsSpan((int)offset, (int)length).ToArray();
        }
        return entries;
    }

    static string DecryptEsfm(byte[] raw, byte[] key)
    {
        using var aes = Aes.Create(); aes.Key = key;
        var plain = aes.DecryptCbc(raw.AsSpan(16, (raw.Length - 16) / 16 * 16), raw.AsSpan(0, 16), PaddingMode.None);
        int end = Array.LastIndexOf(plain, (byte)'>');
        if (end < 0) throw new InvalidDataException("trophy text did not decrypt");
        return Encoding.UTF8.GetString(plain, 0, end + 1);
    }

    static bool KeyFits(byte[] raw, byte[] key)
    {
        using var aes = Aes.Create(); aes.Key = key;
        return aes.DecryptEcb(raw.AsSpan(0, 16), PaddingMode.None).All(b => b == 0);
    }

    static string FindNpCommId(byte[] raw, string gameDir, string wanted)
    {
        var candidates = new List<string>();
        try { candidates.AddRange(Regex.Matches(Encoding.Latin1.GetString(File.ReadAllBytes(Path.Combine(gameDir, "sce_sys", "npbind.dat"))), @"NPWR\d{5}_\d\d").Select(m => m.Value)); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        candidates.Add(wanted); candidates.AddRange(Packs.Values.Select(v => v.Id));
        foreach (var id in candidates.Distinct()) if (KeyFits(raw, TitleKey(id))) return id;
        for (int n = 0; n < 100000; n++) { var id = $"NPWR{n:00000}_00"; if (KeyFits(raw, TitleKey(id))) return id; }
        throw new InvalidDataException("no trophy key fits this pack");
    }

    sealed class Parsed { public string Title = "", Detail = ""; public int Groups; public SortedDictionary<int, Dictionary<string, string>> Trophies = new(); }

    static Parsed ParseXml(string text)
    {
        var root = XDocument.Parse(text).Root!;
        var r = new Parsed
        {
            Title = (root.Element("title-name")?.Value ?? "").Trim(), Detail = (root.Element("title-detail")?.Value ?? "").Trim(),
            Groups = root.Elements("group").Count(),
        };
        foreach (var node in root.Descendants("trophy"))
        {
            if (!int.TryParse((string?)node.Attribute("id"), out var id)) continue;
            r.Trophies[id] = new()
            {
                ["grade"] = (string?)node.Attribute("ttype") ?? "B", ["hidden"] = (string?)node.Attribute("hidden") == "yes" ? "1" : "0",
                ["name"] = (node.Element("name")?.Value ?? "").Trim(), ["detail"] = (node.Element("detail")?.Value ?? "").Trim(),
            };
        }
        return r;
    }

    static string Escape(string t) => t.Replace("\\", "\\\\").Replace("\t", "\\t").Replace("\r", "").Replace("\n", "\\n");
    static string Unescape(string t)
    {
        var o = new StringBuilder();
        for (int i = 0; i < t.Length; i++)
        {
            if (t[i] == '\\' && i + 1 < t.Length) { o.Append(t[i + 1] switch { 't' => '\t', 'n' => '\n', var c => c }); i++; }
            else o.Append(t[i]);
        }
        return o.ToString();
    }

    /// <summary>The cache folder of a game: &lt;data&gt;/out/&lt;exe stem&gt;/trophy (eboot, big2, big3).</summary>
    public static string CacheFolder(Paths p, string game) =>
        Path.Combine(p.DataDir, "out", Path.GetFileNameWithoutExtension(Tables.GameExe(game)).Split('-')[0], "trophy");

    static string? TrpFor(string gameDir, string game, bool own)
    {
        foreach (var name in own ? new[] { Packs[game].Trp, "trophy00.trp" } : new[] { Packs[game].Trp })
        {
            var path = Path.Combine(gameDir, "sce_sys", "trophy", name);
            if (File.Exists(path)) return path;
        }
        return null;
    }

    /// <summary>The trophy list of one game (made from its pack when needed, as trophies.prepare), or null.</summary>
    public static TrophySet? Load(Paths p, JsonObject s, string game)
    {
        var folder = GameFiles.GameFolder(s, game);
        if (folder.Length == 0) return null;
        var own = GameFiles.Str(s, "game_dir_" + game).Trim().Length > 0;
        var lang = int.TryParse(GameFiles.Str(s, "language"), out var l) ? l : 1;
        var outDir = CacheFolder(p, game);
        try { Prepare(folder, game, outDir, lang, own); } catch { return null; }
        return ReadCache(outDir);
    }

    public static string? Prepare(string gameDir, string game, string outDir, int lang, bool own)
    {
        var trp = TrpFor(gameDir, game, own);
        var txt = Path.Combine(outDir, "trophies.txt");
        if (trp == null) { try { File.Delete(txt); } catch { } return null; }
        var stamp = Stamp(trp, lang);
        string current = "";
        try { current = ReadShared(txt).Split('\n').FirstOrDefault(x => x.StartsWith("stamp\t"))?[6..].TrimEnd('\r') ?? ""; } catch { }
        if (current == stamp && ReadCache(outDir) != null) return outDir;
        List<string> lines;
        List<(string Name, byte[] Blob)> pictures;
        try
        {
            var entries = ReadTrp(trp);
            if (!entries.TryGetValue("TROPCONF.ESFM", out var conf)) throw new InvalidDataException("no TROPCONF.ESFM");
            var id = FindNpCommId(conf, gameDir, Packs[game].Id);
            var key = TitleKey(id);
            var structure = ParseXml(DecryptEsfm(conf, key));
            if (entries.TryGetValue($"TROP_{lang:00}.ESFM", out var texts) || entries.TryGetValue("TROP.ESFM", out texts))
            {
                var named = ParseXml(DecryptEsfm(texts, key));
                structure.Title = named.Title; structure.Detail = named.Detail;
                foreach (var (n, t) in named.Trophies)
                {
                    if (!structure.Trophies.TryGetValue(n, out var have)) structure.Trophies[n] = have = t;
                    have["name"] = t["name"]; have["detail"] = t["detail"];
                }
            }
            lines = new List<string> { $"format\t{Format}", "stamp\t" + stamp, "npcommid\t" + id, "title\t" + Escape(structure.Title),
                                       "detail\t" + Escape(structure.Detail), $"groups\t{structure.Groups}" };
            foreach (var (n, t) in structure.Trophies)
                lines.Add(string.Join('\t', "trophy", n.ToString(), t["grade"], t["hidden"], Escape(t["name"]), Escape(t["detail"])));
            lines.Add($"end\t{structure.Trophies.Count}");
            pictures = entries.Where(e => Regex.IsMatch(e.Key, @"^(TROP\d+|ICON0)\.PNG$")).Select(e => (e.Key, e.Value)).ToList();
        }
        catch (Exception e) when (e is IOException or InvalidDataException or System.Xml.XmlException or CryptographicException or UnauthorizedAccessException)
        {
            try { File.Delete(txt); } catch { }
            return null;
        }
        // The pictures first, trophies.txt last, each written whole and renamed into place (run.py's trophies.py may
        // write the same cache at the same time: the same bytes, under its own temporary names). A file held for a
        // moment (the game reading it): the cache there stays as it was and is made again next time.
        try
        {
            Directory.CreateDirectory(outDir);
            foreach (var (name, blob) in pictures) WriteReplacing(Path.Combine(outDir, name), blob);
            WriteReplacing(txt, new UTF8Encoding(false).GetBytes(string.Join("\n", lines) + "\n"));
            return outDir;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            return ReadCache(outDir) != null ? outDir : null;
        }
    }

    /// <summary>What a cache was made from, as trophies.py trp_stamp writes it: the pack's size and time (100 ns) and
    /// the language. No path: .NET's GetFullPath and Python's resolve() name a junction, a mapped drive or a folder's
    /// case differently, and each side then took the other's cache for stale and wrote it again at every look.</summary>
    public static string Stamp(string trp, int lang)
    {
        var fi = new FileInfo(trp);
        return $"{fi.Length}|{(fi.LastWriteTimeUtc - DateTime.UnixEpoch).Ticks * 100}|{lang}";
    }

    static void WriteReplacing(string path, byte[] data)
    {
        var temp = $"{path}.{Environment.ProcessId}.launcher.tmp";
        try
        {
            using (var f = new FileStream(temp, FileMode.Create, FileAccess.Write, FileShare.None))
            {
                f.Write(data);
                f.Flush(true);
            }
            File.Move(temp, path, true);
        }
        catch
        {
            try { File.Delete(temp); } catch { }
            throw;
        }
    }

    /// <summary>A file the game or run.py may write meanwhile, read without keeping it from them: read, write and
    /// delete sharing (.NET's ReadAll* share read only, so the game's append to its unlock log failed then).</summary>
    static string ReadShared(string path)
    {
        using var f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
        using var reader = new StreamReader(f, new UTF8Encoding(false));
        return reader.ReadToEnd();
    }

    public static TrophySet? ReadCache(string outDir)
    {
        string[] lines;
        try { lines = ReadShared(Path.Combine(outDir, "trophies.txt")).Split('\n'); } catch { return null; }
        string id = "", title = "", detail = ""; var list = new List<Trophy>();
        int end = -1;
        foreach (var raw in lines)
        {
            var part = raw.TrimEnd('\r').Split('\t');
            if (part[0] == "format" && (part.Length < 2 || part[1] != Format.ToString())) return null;
            if (part[0] == "end" && part.Length > 1 && part[1].All(char.IsAsciiDigit) && int.TryParse(part[1], out var count)) end = count;
            if (part[0] == "npcommid" && part.Length > 1) id = Unescape(part[1]);
            else if (part[0] == "title" && part.Length > 1) title = Unescape(part[1]);
            else if (part[0] == "detail" && part.Length > 1) detail = Unescape(part[1]);
            else if (part[0] == "trophy" && part.Length >= 6 && int.TryParse(part[1], out var n))
                list.Add(new Trophy(n, part[2], part[3] == "1", Unescape(part[4]), Unescape(part[5])));
        }
        // (no end line, or another count: a file cut short; trophies.py read_cache and the runtime refuse it too)
        return list.Count > 0 && end == list.Count ? new TrophySet(id, title, detail, list, outDir) : null;
    }

    /// <summary>{trophy id: earliest unlock time (unix)} from the game's log.</summary>
    public static Dictionary<int, long> Unlocks(string userDir, string npcommid)
    {
        var unlocked = new Dictionary<int, long>();
        string text;
        try { text = ReadShared(Path.Combine(userDir, "trophy", npcommid + ".log")); } catch { return unlocked; }
        foreach (var line in text.Split('\n'))
        {
            var part = Py.Split(line);
            if (part.Length >= 2 && int.TryParse(part[0], out var n) && long.TryParse(part[1], out var when) && part[0].All(char.IsAsciiDigit) && part[1].All(char.IsAsciiDigit))
                if (!unlocked.TryGetValue(n, out var have) || when < have) unlocked[n] = when;
        }
        return unlocked;
    }
}
