// SPDX-License-Identifier: GPL-3.0-or-later
// Port of uncharted_launcher.py game_info / game_folder / game_available / game_code / the shader index rules and
// scripts/prepare.py sfo / collection_folder.
using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;

namespace Uncharted.Logic;

public sealed record GameInfo(string Title, string Id, string Version, List<string> Games);

public static class GameFiles
{
    /// <summary>param.sfo's values (strings, or uint for the 0x404 integers).</summary>
    public static Dictionary<string, object> Sfo(byte[] data)
    {
        if (data.Length < 20 || data[0] != 0 || data[1] != (byte)'P' || data[2] != (byte)'S' || data[3] != (byte)'F')
            throw new InvalidDataException("bad SFO signature");
        uint keys = BitConverter.ToUInt32(data, 8), values = BitConverter.ToUInt32(data, 12), count = BitConverter.ToUInt32(data, 16);
        var result = new Dictionary<string, object>();
        for (int i = 0; i < count; i++)
        {
            int at = 20 + i * 16;
            if (at + 16 > data.Length) throw new InvalidDataException("short SFO");
            ushort key = BitConverter.ToUInt16(data, at), fmt = BitConverter.ToUInt16(data, at + 2);
            uint size = BitConverter.ToUInt32(data, at + 4), off = BitConverter.ToUInt32(data, at + 12);
            // (64-bit sums: an edited file's offsets are an InvalidDataException, never a wrap round)
            long k0 = (long)keys + key;
            int k1 = k0 < data.Length ? Array.IndexOf(data, (byte)0, (int)k0) : -1;
            if (k1 < 0) throw new InvalidDataException("bad SFO key");
            var name = Encoding.UTF8.GetString(data, (int)k0, k1 - (int)k0);
            int v0 = (int)Math.Min((long)values + off, data.Length);
            var span = data.AsSpan(v0, (int)Math.Min(size, (uint)(data.Length - v0)));
            if (fmt == 0x404)
            {
                if (span.Length < 4) throw new InvalidDataException("short SFO value");
                result[name] = BitConverter.ToUInt32(span);
            }
            else result[name] = Encoding.UTF8.GetString(span).TrimEnd('\0');
        }
        return result;
    }

    static string? SfoString(Dictionary<string, object> v, string key) => v.TryGetValue(key, out var o) ? o as string ?? o.ToString() : null;

    /// <summary>The folder whose box art (sce_sys/icon0.png) the shortcuts take: the first set game that has it, in
    /// order U1, U2, U3 (the collection's folder for any of them; a game sold on its own, U3 alone included), or "".</summary>
    public static string BoxArtFolder(JsonObject s) =>
        Tables.GameKeys.Select(k => GameFolder(s, k)).FirstOrDefault(f => f.Length > 0 && File.Exists(Path.Combine(f, "sce_sys", "icon0.png"))) ?? "";

    /// <summary>The collection's own folder (its eboot.bin is Uncharted 1), not a game dumped on its own.</summary>
    public static bool CollectionFolder(string folder)
    {
        // (all three games' data: Uncharted 1 sold on its own has u1data too, but no collection menu)
        if (Directory.Exists(Path.Combine(folder, "u1data")) && (Directory.Exists(Path.Combine(folder, "u2data")) || Directory.Exists(Path.Combine(folder, "u3data")))) return true;
        try { return Tables.Strings("collection_title_ids").Contains(SfoString(Sfo(File.ReadAllBytes(Path.Combine(folder, "sce_sys", "param.sfo"))), "TITLE_ID") ?? ""); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or InvalidDataException or ArgumentException) { return false; }
    }

    /// <summary>{title, id, version, games} of a game folder, or null (no game executable in it).</summary>
    public static GameInfo? Info(string? folder)
    {
        folder = string.IsNullOrEmpty(folder) ? "." : folder;
        var present = Tables.Games.Where(g => File.Exists(Path.Combine(folder, g.Exe))).Select(g => g.Key).ToList();
        if (present.Count == 0) return null;
        var name = Path.GetFileName(Path.GetFullPath(folder).TrimEnd('\\', '/'));
        string title = "Uncharted", id = FolderId(name), version = "?";
        try
        {
            var v = Sfo(File.ReadAllBytes(Path.Combine(folder, "sce_sys", "param.sfo")));
            var versions = new[] { SfoString(v, "APP_VER"), SfoString(v, "VERSION") }.Where(x => !string.IsNullOrEmpty(x)).Cast<string>().ToList();
            title = (SfoString(v, "TITLE") ?? title).Replace("™", "").Trim();
            if (SfoString(v, "TITLE_ID") is { } sfoId && IsTitleId(sfoId)) id = sfoId;
            if (versions.Count > 0)
                version = versions.Aggregate((a, b) => Py.CompareTuples(DigitParts(b), DigitParts(a)) > 0 ? b : a);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or InvalidDataException or ArgumentException) { }
        return new GameInfo(title, id, version, present);
    }

    /// <summary>A title id as the PS4 has them (CUSA02343: four capital letters, five digits). Only that from param.sfo
    /// names folders (savedata/1/&lt;id&gt;, the shader cache's &lt;id&gt;-&lt;build&gt;): an edited file cannot name one
    /// elsewhere (the game takes the same rule, runtime_title_id_shape).</summary>
    public static bool IsTitleId(string? id) => id != null && Regex.IsMatch(id, "^[A-Z]{4}[0-9]{5}$");

    /// <summary>The id of a folder without a usable param.sfo: its name with letters, digits, "_" and "-" only.</summary>
    public static string FolderId(string name)
    {
        var id = Regex.Replace(name, "[^A-Za-z0-9_-]", "_");
        return id.Length > 0 ? id : "UNKNOWN";
    }

    static List<long> DigitParts(string v) => v.Split('.').Where(p => p.Length > 0 && p.All(char.IsAsciiDigit)).Select(long.Parse).ToList();

    /// <summary>Where one game is: its own folder (Game page), else the collection folder.</summary>
    public static string GameFolder(JsonObject s, string key)
    {
        var own = Str(s, "game_dir_" + key).Trim();
        return own.Length > 0 ? own : Str(s, "game_dir").Trim();
    }

    public static string Str(JsonObject s, string key) => s.TryGetPropertyValue(key, out var n) && n != null ? (Store.Plain(n) is string t ? t : Store.Plain(n) is bool b ? (b ? "True" : "False") : n.ToString()) : "";

    /// <summary>The game's executable is in its folder (a game dumped on its own may have it as eboot.bin).</summary>
    public static bool Available(JsonObject s, string key)
    {
        var folder = GameFolder(s, key);
        if (folder.Length == 0) return false;
        if (File.Exists(Path.Combine(folder, Tables.GameExe(key)))) return true;
        var own = Str(s, "game_dir_" + key).Trim();
        return own.Length > 0 && File.Exists(Path.Combine(folder, "eboot.bin")) && !CollectionFolder(folder);
    }

    public static string? Executable(JsonObject s, string key)
    {
        var folder = GameFolder(s, key);
        var exe = Path.Combine(folder, Tables.GameExe(key));
        if (!File.Exists(exe)) exe = Path.Combine(folder, "eboot.bin");
        return File.Exists(exe) ? exe : null;
    }

    static readonly Dictionary<(string, long, DateTime), string> hashes = new();

    /// <summary>SHA-1 of an executable's game code: its loaded segments when it is signed, else the whole file; "" unreadable.</summary>
    public static string ExecutableHash(string path)
    {
        FileInfo fi;
        try { fi = new FileInfo(path); if (!fi.Exists) return ""; } catch { return ""; }
        var key = (fi.FullName, fi.Length, fi.LastWriteTimeUtc);
        lock (hashes) if (hashes.TryGetValue(key, out var known)) return known;
        string digest;
        try
        {
            using var f = File.OpenRead(path);
            using var sha = IncrementalHash.CreateHash(HashAlgorithmName.SHA1);
            var head = new byte[0x20];
            int got = f.ReadAtLeast(head, head.Length, false);
            if (got == 0x20 && head[0] == 0x4f && head[1] == 0x15 && head[2] == 0x3d && head[3] == 0x1d)
            {
                int count = BitConverter.ToUInt16(head, 0x18);
                var entries = new List<(ulong props, ulong offset, ulong size)>();
                var e = new byte[32];
                for (int i = 0; i < count; i++)
                {
                    if (f.ReadAtLeast(e, 32, false) < 32) return "";
                    entries.Add((BitConverter.ToUInt64(e, 0), BitConverter.ToUInt64(e, 8), BitConverter.ToUInt64(e, 16)));
                }
                var buf = new byte[1 << 20];
                foreach (var (props, offset, size) in entries)
                {
                    if ((props & 0x800) == 0) continue;
                    f.Seek((long)offset, SeekOrigin.Begin);
                    ulong left = size;
                    while (left > 0)
                    {
                        int n = f.Read(buf, 0, (int)Math.Min((ulong)buf.Length, left));
                        if (n <= 0) break;
                        sha.AppendData(buf, 0, n); left -= (ulong)n;
                    }
                }
            }
            else
            {
                f.Seek(0, SeekOrigin.Begin);
                var buf = new byte[1 << 20]; int n;
                while ((n = f.Read(buf, 0, buf.Length)) > 0) sha.AppendData(buf, 0, n);
            }
            digest = Convert.ToHexStringLower(sha.GetHashAndReset());
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { return ""; }
        lock (hashes) hashes[key] = digest;
        return digest;
    }

    /// <summary>"1.00" or "1.02" for a known build, "" for an unknown one, null without an executable.</summary>
    public static string? GameCode(JsonObject s, string key)
    {
        var exe = Executable(s, key);
        if (exe == null) return null;
        return Tables.Launcher["game_code"]![ExecutableHash(exe)] is JsonNode n ? (string)n! : "";
    }

    /// <summary>The shipped shader index for a copy: its own title's, else (a release the port ships none for, e.g. a
    /// game sold on its own: EU Uncharted 3 CUSA03282's program is byte for byte the collection's 1.02 one, its data the
    /// collection's plus five voice archives) one made for the same game code whose game files all exist in this copy.
    /// Safe: the game checks each shader it reads from an index against the shader's own hash and scans the files
    /// itself when any does not match (vk_pipeline_serialization.cpp).</summary>
    static string? IndexFor(string id, string? code, string? folder = null)
    {
        var rows = Tables.Rows("shader_indexes");
        if (rows.FirstOrDefault(r => r[0] == id && r[1] == code)?[2] is { } own) return own;
        if (string.IsNullOrEmpty(code) || string.IsNullOrEmpty(folder)) return null;
        var key = (folder, code);
        lock (borrowed) if (borrowed.TryGetValue(key, out var known)) return known;
        string? pick = null;
        foreach (var r in rows.Where(r => r[1] == code))
            if (IndexFilesPresent(r[2], folder)) { pick = r[2]; break; }
        lock (borrowed) borrowed[key] = pick;
        return pick;
    }

    static readonly Dictionary<(string, string), string?> borrowed = new();

    /// <summary>The port's shaders folder (set by Paths when it is made: the launcher makes one at its start).</summary>
    public static string IndexDir { get; set; } = "";

    /// <summary>Every game file an index names ("F &lt;path&gt;" lines) is in the folder.</summary>
    static bool IndexFilesPresent(string index, string folder)
    {
        if (IndexDir.Length == 0) return false;
        var path = Path.Combine(IndexDir, index);
        try
        {
            if (!File.Exists(path)) return false;
            // (only the data folders this copy has: a game sold on its own has its own u?data alone, and a game reads its
            // own shaders only; the index lists data files, no program)
            int files = 0;
            var tops = new Dictionary<string, bool>(StringComparer.OrdinalIgnoreCase);
            foreach (var line in File.ReadLines(path))
            {
                if (!line.StartsWith("F ")) continue;
                var rel = line[2..];
                var top = rel.Split('/')[0];
                if (!tops.TryGetValue(top, out var has)) tops[top] = has = Directory.Exists(Path.Combine(folder, top));
                if (!has) continue;
                if (!File.Exists(Path.Combine(folder, rel.Replace('/', Path.DirectorySeparatorChar)))) return false;
                files++;
            }
            return files > 0;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return false; }
    }

    static bool Truthy(JsonObject s, string key) => s.TryGetPropertyValue(key, out var n) && n != null &&
        Store.Plain(n) switch { bool b => b, string t => t.Length > 0, long l => l != 0, double d => d != 0, _ => true };

    /// <summary>The game's version when the shader preparation is not used on this copy, else "".</summary>
    public static string UnsupportedVersion(JsonObject s, string key)
    {
        var info = Info(GameFolder(s, key));
        if (info == null) return "";
        var code = GameCode(s, key);
        if (code == null || IndexFor(info.Id, code, GameFolder(s, key)) != null || (code.Length > 0 && Truthy(s, "prep_unknown_versions"))) return "";
        return info.Version;
    }

    public static bool NeedsIndexScan(JsonObject s, string key)
    {
        var info = Info(GameFolder(s, key));
        if (info == null || !Truthy(s, "prep_unknown_versions")) return false;
        var code = GameCode(s, key);
        return !string.IsNullOrEmpty(code) && IndexFor(info.Id, code, GameFolder(s, key)) == null;
    }

    public static bool KnownCodeWithoutIndex(JsonObject s, string key)
    {
        var info = Info(GameFolder(s, key));
        if (info == null) return false;
        var code = GameCode(s, key);
        return !string.IsNullOrEmpty(code) && IndexFor(info.Id, code, GameFolder(s, key)) == null;
    }

    /// <summary>shaders/&lt;index&gt; for this copy's title and game code, or null.</summary>
    public static string? ShaderLocations(string shipList, JsonObject s, string key)
    {
        var info = Info(GameFolder(s, key));
        var name = info != null ? IndexFor(info.Id, GameCode(s, key), GameFolder(s, key)) : null;
        return name != null ? Path.Combine(Path.GetDirectoryName(shipList)!, name) : null;
    }
}
