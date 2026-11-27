// SPDX-License-Identifier: GPL-3.0-or-later
// Port of uncharted_launcher.py shader_list / shader_cache_dirs / shader_pack_id / shaders_prepared / clear_cache.
using System.Text;
using System.Text.Json.Nodes;

namespace Uncharted.Logic;

public static class Shaders
{
    public const string ClearedCache = "cache.cleared-";
    public const string ShaderPack = "shaders.pack";
    static readonly byte[] PackPort = Encoding.ASCII.GetBytes("Uncharted PC").Concat(new byte[4]).ToArray();

    /// <summary>(shaders/&lt;game&gt;_variants.txt, shaders/&lt;game&gt;_keys.txt) or null.</summary>
    public static (string Ship, string Keys)? List(Paths p, string key)
    {
        var ship = Path.Combine(p.ShadersDir, key + "_variants.txt");
        return File.Exists(ship) ? (ship, Path.Combine(p.ShadersDir, key + "_keys.txt")) : null;
    }

    /// <summary>The game's shader cache folders (&lt;title id&gt;-&lt;build&gt;, not the dotted backups).</summary>
    public static List<string> CacheDirs(Paths p, JsonObject s, string key)
    {
        var info = GameFiles.Info(GameFiles.GameFolder(s, key));
        var root = Path.Combine(p.UserDir, "cache");
        if (info == null || !Directory.Exists(root)) return new();
        try
        {
            return Directory.EnumerateDirectories(root, info.Id + "*")
                .Where(d => !Path.GetFileName(d).Contains('.') && Path.GetFileName(d).StartsWith(info.Id, StringComparison.Ordinal))
                .OrderBy(d => d, StringComparer.Ordinal).ToList();
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return new(); }
    }

    /// <summary>The id of a cache folder's shaders.pack (16 hex digits), or null. The header (cache_pack.cpp): magic
    /// BBSHPACK, format version, header size, id, creation time, the port's name (16 bytes), 8 reserved, the XXH3-64 of
    /// the 56 bytes before it. A header whose checksum fails has no id: the game gives that pack a new one.</summary>
    public static string? PackId(string folder)
    {
        var head = new byte[64];
        try
        {
            // Every share mode: the game opens the pack for writing (and renames a new one over it) while the launcher
            // reads, at its start and after it makes the pack new or compacts it; a read that shared no write or delete
            // made that open fail and left the game without a shader cache for the session.
            using var f = new FileStream(Path.Combine(folder, ShaderPack), FileMode.Open, FileAccess.Read,
                                         FileShare.ReadWrite | FileShare.Delete);
            if (f.ReadAtLeast(head, 64, false) < 64) return null;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return null; }
        if (Encoding.ASCII.GetString(head, 0, 8) != "BBSHPACK" || BitConverter.ToUInt32(head, 8) != 1) return null;
        var port = head.AsSpan(32, 16);
        if (!port.SequenceEqual(PackPort) && !port.SequenceEqual(new byte[16])) return null;
        if (BitConverter.ToUInt64(head, 56) != Xxh3Short(head.AsSpan(0, 56))) return null;
        return BitConverter.ToUInt64(head, 16).ToString("x16");
    }

    /// <summary>XXH3-64 (seed 0) of 17 to 64 bytes (xxHash's XXH3_len_17to128_64b with its default secret): the pack
    /// header's checksum.</summary>
    public static ulong Xxh3Short(ReadOnlySpan<byte> data)
    {
        ReadOnlySpan<byte> secret =
        [
            0xb8, 0xfe, 0x6c, 0x39, 0x23, 0xa4, 0x4b, 0xbe, 0x7c, 0x01, 0x81, 0x2c, 0xf7, 0x21, 0xad, 0x1c,
            0xde, 0xd4, 0x6d, 0xe9, 0x83, 0x90, 0x97, 0xdb, 0x72, 0x40, 0xa4, 0xa4, 0xb7, 0xb3, 0x67, 0x1f,
            0xcb, 0x79, 0xe6, 0x4e, 0xcc, 0xc0, 0xe5, 0x78, 0x82, 0x5a, 0xd0, 0x7d, 0xcc, 0xff, 0x72, 0x21,
            0xb8, 0x08, 0x46, 0x74, 0xf7, 0x43, 0x24, 0x8e, 0xe0, 0x35, 0x90, 0xe6, 0x81, 0x3a, 0x26, 0x4c,
        ];
        int n = data.Length;
        if (n <= 16 || n > 64) throw new ArgumentException("17 to 64 bytes", nameof(data));
        ulong acc = unchecked((ulong)n * 0x9E3779B185EBCA87UL);
        if (n > 32) acc = unchecked(acc + Mix16(data, 16, secret, 32) + Mix16(data, n - 32, secret, 48));
        acc = unchecked(acc + Mix16(data, 0, secret, 0) + Mix16(data, n - 16, secret, 16));
        acc ^= acc >> 37;
        acc = unchecked(acc * 0x165667919E3779F9UL);
        return acc ^ (acc >> 32);

        static ulong Word(ReadOnlySpan<byte> b, int at) => BitConverter.ToUInt64(b.Slice(at, 8));
        static ulong Mix16(ReadOnlySpan<byte> input, int at, ReadOnlySpan<byte> s, int sat)
        {
            ulong high = Math.BigMul(Word(input, at) ^ Word(s, sat), Word(input, at + 8) ^ Word(s, sat + 8), out ulong low);
            return low ^ high;
        }
    }

    /// <summary>True when the game left its prepared marker for the current list, cache versions and pack; false when
    /// not; null with no list (shaders_prepared).</summary>
    public static bool? Prepared(Paths p, JsonObject s, string key)
    {
        if (List(p, key) is not { } lists) return null;
        var stamp = new FileInfo(lists.Ship).Length.ToString();
        var marker = (string)Tables.Launcher["shader_marker"]! + Path.GetFileNameWithoutExtension(lists.Ship);
        var versions = (string)Tables.Launcher["shader_cache_versions"]!;
        var identity = (string)Tables.Launcher["shader_marker_identity"]!;
        foreach (var folder in CacheDirs(p, s, key))
        {
            string text;
            try { text = File.ReadAllText(Path.Combine(folder, marker)); }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { continue; }
            var lines = text.Replace("\r\n", "\n").Split('\n').Select(l => l.Trim()).ToList();
            var words = Py.Split(lines[0]);
            if (words.Length == 0 || words[0] != stamp) continue;
            var ci = Array.IndexOf(words[..^1], "cache");
            if (ci < 0 || words[ci + 1] != versions) continue;
            var id = PackId(folder);
            if (id != null && lines.Count > 2 && lines[1] == "pack " + id && lines[2] == identity) return true;
        }
        return false;
    }

    /// <summary>Prepare again: the selected game's markers deleted (the next start prepares it).</summary>
    public static void ForgetPreparation(Paths p, JsonObject s, string key)
    {
        if (List(p, key) is not { } lists) return;
        var marker = (string)Tables.Launcher["shader_marker"]! + Path.GetFileNameWithoutExtension(lists.Ship);
        foreach (var folder in CacheDirs(p, s, key))
            try { File.Delete(Path.Combine(folder, marker)); } catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
    }

    /// <summary>Deletes the caches set aside by Clear shader cache.</summary>
    public static void DeleteClearedCaches(Paths p)
    {
        try
        {
            foreach (var d in Directory.EnumerateDirectories(p.UserDir, ClearedCache + "*"))
                try { Directory.Delete(d, true); } catch { }
        }
        catch { }
    }

    /// <summary>The cache folder renamed at once (the next start finds none), deleted on a thread.</summary>
    public static void ClearCache(Paths p)
    {
        var cache = Path.Combine(p.UserDir, "cache");
        if (Directory.Exists(cache))
        {
            var ns = (DateTime.UtcNow - DateTime.UnixEpoch).Ticks * 100;
            Directory.Move(cache, Path.Combine(p.UserDir, ClearedCache + ns));
            Task.Run(() => DeleteClearedCaches(p));
        }
    }
}
