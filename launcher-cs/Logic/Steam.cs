// SPDX-License-Identifier: GPL-3.0-or-later
// Port of launcher/bbport_steam.py: the game in Steam as a non-Steam shortcut (userdata/<id>/config/shortcuts.vdf,
// Valve's binary KeyValues: type byte 0 map / 1 string / 2 int32 / 7 uint64, NUL-ended key, value; 8 ends a map).
using System.Diagnostics;
using System.Text;

namespace Uncharted.Logic;

public static class Steam
{
    const byte MAP = 0, STRING = 1, INT32 = 2, UINT64 = 7, END = 8;

    /// <summary>One field. KeyBytes: the key as the file had it (null: Key in UTF-8); a string read from the file is a
    /// Raw (its bytes as they were), one made here a string.</summary>
    public sealed record Item(byte Kind, string Key, object Value, byte[]? KeyBytes = null);

    /// <summary>A string of the file, kept as its bytes: other entries' texts (not always UTF-8) are written back
    /// exactly as they were. ToString(): the text (UTF-8).</summary>
    public sealed class Raw
    {
        public readonly byte[] Bytes;
        public Raw(byte[] bytes) { Bytes = bytes; }
        public override string ToString() => Encoding.UTF8.GetString(Bytes);
    }

    // (Steam's own file has 4 levels: root, shortcuts, an entry, its tags)
    const int MaxDepth = 16;

    static byte[] CString(byte[] d, ref int at)
    {
        int end = Array.IndexOf(d, (byte)0, at);
        if (end < 0) throw new InvalidDataException("unterminated string in shortcuts.vdf");
        var s = d[at..end]; at = end + 1; return s;
    }

    static int Take(byte[] d, ref int at, int size)
    {
        if (d.Length - at < size) throw new InvalidDataException("shortcuts.vdf ends inside a number");
        at += size; return at - size;
    }

    public static List<Item> Parse(byte[] d, ref int at, int depth = 0)
    {
        if (depth > MaxDepth) throw new InvalidDataException("shortcuts.vdf is nested deeper than Steam's");
        var items = new List<Item>();
        while (at < d.Length)
        {
            var kind = d[at++];
            if (kind == END) return items;
            var key = CString(d, ref at);
            object value = kind switch
            {
                MAP => Parse(d, ref at, depth + 1),
                STRING => new Raw(CString(d, ref at)),
                INT32 => BitConverter.ToInt32(d, Take(d, ref at, 4)),
                UINT64 => BitConverter.ToUInt64(d, Take(d, ref at, 8)),
                _ => throw new InvalidDataException($"unknown field type {kind} in shortcuts.vdf"),
            };
            items.Add(new Item(kind, Encoding.UTF8.GetString(key), value, key));
        }
        return items;
    }

    public static byte[] Dump(List<Item> items)
    {
        var o = new MemoryStream();
        foreach (var it in items)
        {
            o.WriteByte(it.Kind); o.Write(it.KeyBytes ?? Encoding.UTF8.GetBytes(it.Key)); o.WriteByte(0);
            switch (it.Kind)
            {
                case MAP: o.Write(Dump((List<Item>)it.Value)); o.WriteByte(END); break;
                case STRING: o.Write(it.Value is Raw r ? r.Bytes : Encoding.UTF8.GetBytes(it.Value.ToString() ?? "")); o.WriteByte(0); break;
                case INT32: o.Write(BitConverter.GetBytes((int)it.Value)); break;
                case UINT64: o.Write(BitConverter.GetBytes((ulong)it.Value)); break;
            }
        }
        return o.ToArray();
    }

    /// <summary>The id Steam gives a non-Steam game: CRC32 of the quoted exe and the name, top bit set.</summary>
    public static uint ShortcutId(string exe, string name) => Crc32(Encoding.UTF8.GetBytes(exe + name)) | 0x80000000;

    static uint Crc32(byte[] data)
    {
        uint crc = 0xFFFFFFFF;
        foreach (var b in data) { crc ^= b; for (int k = 0; k < 8; k++) crc = (crc & 1) != 0 ? 0xEDB88320u ^ (crc >> 1) : crc >> 1; }
        return crc ^ 0xFFFFFFFF;
    }

    static List<Item> Entry(string name, string exe, string startDir, string icon, string options)
    {
        var quoted = $"\"{exe}\"";
        return new()
        {
            new(INT32, "appid", unchecked((int)ShortcutId(quoted, name))),
            new(STRING, "AppName", name), new(STRING, "Exe", quoted), new(STRING, "StartDir", $"\"{startDir}\""),
            new(STRING, "icon", icon), new(STRING, "ShortcutPath", ""), new(STRING, "LaunchOptions", options),
            new(INT32, "IsHidden", 0), new(INT32, "AllowDesktopConfig", 1), new(INT32, "AllowOverlay", 1),
            new(INT32, "OpenVR", 0), new(INT32, "Devkit", 0), new(STRING, "DevkitGameID", ""),
            new(INT32, "DevkitOverrideAppID", 0), new(INT32, "LastPlayTime", 0), new(STRING, "FlatpakAppID", ""),
            new(MAP, "tags", new List<Item>()),
        };
    }

    /// <summary>Adds the shortcut, or updates the entry that starts the same exe, or one of `replaces` (an older entry
    /// of the same installation; keeping play time and tags). The file as it was before the launcher first changed it
    /// is kept as shortcuts.vdf.bak (never written over by a later Add); the new one is written through a temporary
    /// file and a rename. A file that cannot be read is an InvalidDataException and is not touched. Returns "added" or
    /// "updated".</summary>
    public static string AddShortcut(string vdfPath, string name, string exe, string startDir, string icon, string options = "",
                                     IEnumerable<string>? replaces = null)
    {
        var data = File.Exists(vdfPath) ? File.ReadAllBytes(vdfPath) : Array.Empty<byte>();
        int at = 0;
        var root = data.Length > 0 ? Parse(data, ref at) : new List<Item>();
        var shortcuts = root.FirstOrDefault(i => i.Kind == MAP && i.Key.Equals("shortcuts", StringComparison.OrdinalIgnoreCase))?.Value as List<Item>;
        if (shortcuts == null) { shortcuts = new(); root.Add(new Item(MAP, "shortcuts", shortcuts)); }
        var fresh = Entry(name, exe, startDir, icon, options);
        var targets = new[] { exe }.Concat(replaces ?? Array.Empty<string>()).Select(x => $"\"{x}\"".ToLowerInvariant()).ToHashSet();
        string result = "added";
        bool Starts(Item e, string t) => e.Kind == MAP && ((List<Item>)e.Value).Any(f => f.Key.Equals("exe", StringComparison.OrdinalIgnoreCase) && f.Value.ToString()!.ToLowerInvariant() == t);
        int index = shortcuts.FindIndex(e => Starts(e, $"\"{exe}\"".ToLowerInvariant()));
        if (index < 0) index = shortcuts.FindIndex(e => targets.Any(t => Starts(e, t)));
        if (index >= 0)
        {
            var old = ((List<Item>)shortcuts[index].Value).GroupBy(f => f.Key.ToLowerInvariant()).ToDictionary(g => g.Key, g => g.Last());
            var kept = new[] { "lastplaytime", "tags" };
            shortcuts[index] = new Item(MAP, shortcuts[index].Key, fresh.Select(f => kept.Contains(f.Key.ToLowerInvariant()) && old.TryGetValue(f.Key.ToLowerInvariant(), out var o) ? o : f).ToList());
            result = "updated";
        }
        else shortcuts.Add(new Item(MAP, shortcuts.Count.ToString(), fresh));
        if (data.Length > 0 && !File.Exists(vdfPath + ".bak")) File.WriteAllBytes(vdfPath + ".bak", data);
        Directory.CreateDirectory(Path.GetDirectoryName(vdfPath)!);
        // (a crash mid-write leaves the old file, never a broken one)
        var tmp = vdfPath + ".launcher.tmp";
        using (var f = new FileStream(tmp, FileMode.Create, FileAccess.Write, FileShare.None)) { f.Write(Dump(root).Append(END).ToArray()); f.Flush(true); }
        File.Move(tmp, vdfPath, true);
        return result;
    }

    /// <summary>The Linux Steam folders, the native ones first, then the Flatpak's.</summary>
    static readonly string[] LinuxFolders = { ".steam/steam", ".local/share/Steam", ".var/app/com.valvesoftware.Steam/.local/share/Steam" };
    const string FlatpakFolder = ".var/app/com.valvesoftware.Steam/.local/share/Steam";

    /// <summary>Steam's folder from the registry (Linux: the first of its usual folders that has userdata), or null.</summary>
    public static string? Folder()
    {
        if (!OperatingSystem.IsWindows())
        {
            var home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
            foreach (var f in LinuxFolders)
            {
                var path = Path.Combine(home, f);
                if (Directory.Exists(Path.Combine(path, "userdata"))) return Path.GetFullPath(path);
            }
            return null;
        }
        try
        {
            using var key = Microsoft.Win32.Registry.CurrentUser.OpenSubKey(@"Software\Valve\Steam");
            var path = key?.GetValue("SteamPath") as string;
            return path != null && Directory.Exists(path) ? Path.GetFullPath(path) : null;
        }
        catch { return null; }
    }

    /// <summary>userdata/&lt;account&gt;/config of the accounts that used Steam on this PC.</summary>
    public static List<string> UserConfigs(string steam)
    {
        var users = Path.Combine(steam, "userdata");
        if (!Directory.Exists(users)) return new();
        return Directory.EnumerateDirectories(users).Where(d => Path.GetFileName(d).All(char.IsAsciiDigit) && Path.GetFileName(d) != "0")
            .OrderBy(d => d, StringComparer.Ordinal).Select(d => Path.Combine(d, "config")).ToList();
    }

    public static bool Running() => Process.GetProcessesByName("steam").Length > 0;

    /// <summary>The command that asks Steam to close (steam.exe -shutdown; Linux: steam, or the Flatpak's).</summary>
    public static ProcessStartInfo Shutdown(string steam)
    {
        if (OperatingSystem.IsWindows())
            return new ProcessStartInfo(Path.Combine(steam, "steam.exe"), "-shutdown") { UseShellExecute = false, CreateNoWindow = true };
        var flatpak = steam.EndsWith(FlatpakFolder.Replace('/', Path.DirectorySeparatorChar), StringComparison.Ordinal);
        return flatpak ? new ProcessStartInfo("flatpak", "run com.valvesoftware.Steam -shutdown") { UseShellExecute = false }
                       : new ProcessStartInfo("steam", "-shutdown") { UseShellExecute = false };
    }
}
