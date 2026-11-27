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

    /// <summary>The id of a cache folder's shaders.pack (16 hex digits), or null.</summary>
    public static string? PackId(string folder)
    {
        var head = new byte[64];
        try
        {
            using var f = File.OpenRead(Path.Combine(folder, ShaderPack));
            if (f.ReadAtLeast(head, 64, false) < 64) return null;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return null; }
        if (Encoding.ASCII.GetString(head, 0, 8) != "BBSHPACK" || BitConverter.ToUInt32(head, 8) != 1) return null;
        var port = head.AsSpan(32, 16);
        if (!port.SequenceEqual(PackPort) && !port.SequenceEqual(new byte[16])) return null;
        return BitConverter.ToUInt64(head, 16).ToString("x16");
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
