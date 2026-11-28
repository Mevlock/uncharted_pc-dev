// SPDX-License-Identifier: GPL-3.0-or-later
// Port of scripts/port_options.py: the options' table (from ui/options.json) and their store, bbport.ini.
using System.Text;
using System.Text.Json.Nodes;

namespace Uncharted.Logic;

public sealed class Option
{
    public required string Key, Launcher, Kind, Default, Page, Section, Label, Desc, Row, When;
    public required bool Live;
    public required List<(string Value, string Name)> Values;
    public (double Low, double High, double Step, string Format)? Slider;
    public required List<string> Env, Games;
    public required Dictionary<string, Dictionary<string, string>> Sets;

    public const string Toggle = "toggle", Choice = "choice", SliderKind = "slider", Text = "text";

    /// <summary>value as the store keeps it, or null when it is not one of this option's (port_options Option.normal).
    /// A bool comes in as "1"/"0".</summary>
    public string? Normal(object? value)
    {
        string v = value switch
        {
            bool b => b ? "1" : "0",
            null => "None",
            double d => PyStr(d),
            JsonValue j when j.TryGetValue<bool>(out var jb) => jb ? "1" : "0",
            _ => value.ToString() ?? "",
        };
        v = v.Trim();
        switch (Kind)
        {
            case Toggle:
                return v.ToLowerInvariant() switch { "1" or "true" or "on" => "1", "0" or "false" or "off" => "0", _ => null };
            case Choice:
                if (Values.Any(x => x.Value == v)) return v;
                if (Slider is { } s)
                {
                    var n = Store.Number(v);
                    return n != null && s.Low <= Py.Float(n) && Py.Float(n) <= s.High ? n : null;
                }
                return null;
            case SliderKind:
                var num = Store.Number(v);
                if (num == null) return null;
                return Store.Number(Py.Clamp(Slider!.Value.Low, Slider.Value.High, Py.Float(num)!.Value));
        }
        return v.Replace('\n', ' ').Replace('\r', ' ');
    }

    /// <summary>str(float) as Python writes it (2.0, 0.25, 1e+16).</summary>
    public static string PyStr(double d) =>
        double.IsFinite(d) && d == Math.Floor(d) && Math.Abs(d) < 1e16 ? d.ToString("F1", Py.Inv) : d.ToString("R", Py.Inv);

    /// <summary>when as [(key, value, wanted)].</summary>
    public IEnumerable<(string Key, string Value, bool Wanted)> Conditions()
    {
        foreach (var part in When.Split(',', StringSplitOptions.RemoveEmptyEntries))
        {
            var i = part.IndexOf('=');
            var key = part[..i]; var value = part[(i + 1)..];
            yield return key.EndsWith('!') ? (key[..^1], value, false) : (key, value, true);
        }
    }
}

/// <summary>The options' table and the store (bbport.ini).</summary>
/// <summary>bbport.ini is there but could not be read: the launcher neither takes it for an empty store nor writes it.</summary>
public sealed class StoreUnreadableException : IOException
{
    public StoreUnreadableException(string path, Exception cause) : base($"{Path.GetFileName(path)} could not be read ({cause.Message})", cause) { }
}

public static class Store
{
    public static readonly List<Option> Options = LoadTable();
    public static readonly Dictionary<string, Option> ByKey = Options.ToDictionary(o => o.Key);
    public static readonly Dictionary<string, Option> ByLauncher = Options.ToDictionary(o => o.Launcher);
    public static int StoreVersion => (int)Tables.OptionsJson["store_version"]!;
    public static string VersionKey => (string)Tables.OptionsJson["version_key"]!;
    public static List<string> PreparationLists => Tables.OptionsJson["preparation_lists"]!.AsArray().Select(n => (string)n!).ToList();

    static List<Option> LoadTable()
    {
        var list = new List<Option>();
        foreach (var n in Tables.OptionsJson["options"]!.AsArray())
        {
            var o = n!.AsObject();
            var sets = new Dictionary<string, Dictionary<string, string>>();
            foreach (var (k, v) in o["sets"]!.AsObject())
                sets[k] = v!.AsObject().ToDictionary(p => p.Key, p => (string)p.Value!);
            (double, double, double, string)? slider = null;
            if (o["slider"] is JsonArray sa) slider = ((double)sa[0]!, (double)sa[1]!, (double)sa[2]!, (string)sa[3]!);
            list.Add(new Option
            {
                Key = (string)o["key"]!, Launcher = (string)o["launcher"]!, Kind = (string)o["kind"]!,
                Default = (string)o["default"]!, Live = (bool)o["live"]!, Page = (string)o["page"]!,
                Section = (string)o["section"]!, Label = (string)o["label"]!, Desc = (string)o["desc"]!,
                Row = (string)o["row"]!, When = (string)o["when"]!,
                Values = o["values"]!.AsArray().Select(v => ((string)v![0]!, (string)v[1]!)).ToList(),
                Slider = slider,
                Env = o["env"]!.AsArray().Select(v => (string)v!).ToList(),
                Games = o["games"]!.AsArray().Select(v => (string)v!).ToList(),
                Sets = sets,
            });
        }
        return list;
    }

    /// <summary>A number as the store writes it ('0.2', '1', '203'), or null (port_options.number).</summary>
    public static string? Number(object? value)
    {
        double? f = value switch { double d => d, int i => i, string s => Py.Float(s), _ => Py.Float(value?.ToString()) };
        if (f == null) return null;
        var s2 = Py.Fixed(f.Value, 4).TrimEnd('0').TrimEnd('.');
        return s2.Length == 0 ? "0" : s2;
    }

    public static Dictionary<string, string> Defaults() => Options.ToDictionary(o => o.Key, o => o.Default);

    /// <summary>Every `key=value` line of the file ({} when there is none). A file that is there but cannot be read
    /// (held by the game replacing it, an antivirus) is tried again for a moment, then StoreUnreadableException: never
    /// taken for an empty store.</summary>
    public static Dictionary<string, string> ReadIni(string path)
    {
        var values = new Dictionary<string, string>();
        if (ReadStoreText(path) is not { } text) return values;
        foreach (var line in Py.Lines(text))
        {
            if (line.Contains('=') && !line.TrimStart().StartsWith('#'))
            {
                var i = line.IndexOf('=');
                values[line[..i].Trim()] = line[(i + 1)..].Trim();
            }
        }
        return values;
    }

    /// <summary>A text file as Python's read_text(encoding='utf-8', errors='replace') reads it (a BOM stays a character).</summary>
    public static string ReadText(string path) => new UTF8Encoding(false, false).GetString(File.ReadAllBytes(path));

    /// <summary>The store's text, null when there is no file. Any other failure (a sharing violation or access denied
    /// while the game replaces the file, an antivirus or backup tool holding it) is tried again for half a second, then
    /// thrown as StoreUnreadableException.</summary>
    public static string? ReadStoreText(string path, int tries = 10)
    {
        for (int attempt = 1; ; attempt++)
        {
            try { return ReadText(path); }
            catch (Exception e) when (e is FileNotFoundException or DirectoryNotFoundException) { return null; }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
                if (attempt >= tries) throw new StoreUnreadableException(path, e);
                Thread.Sleep(50);
            }
        }
    }

    /// <summary>The temporary name of WriteAtomic: the launcher's own, never the game's (bbport_settings.cpp and the
    /// in-game Controls page write `&lt;file&gt;.tmp`): the two never write or rename each other's temporary file.</summary>
    public const string TempSuffix = ".launcher.tmp";

    /// <summary>Writes a whole file through a temporary file and a rename: a crash mid-write leaves the old file.</summary>
    public static void WriteAtomic(string path, string text) => WriteAtomic(path, new UTF8Encoding(false).GetBytes(text));

    /// <summary>Writes a whole file through a temporary file (flushed to the disk) and a rename: a crash or a power cut
    /// mid-write leaves the old file, never a short or zeroed one.</summary>
    public static void WriteAtomic(string path, byte[] data)
    {
        var tmp = path + TempSuffix;
        // (a fresh installation: the data folder is made by the first setting written)
        if (Path.GetDirectoryName(path) is { Length: > 0 } dir) Directory.CreateDirectory(dir);
        using (var f = new FileStream(tmp, FileMode.Create, FileAccess.Write, FileShare.None))
        {
            f.Write(data);
            f.Flush(true);
        }
        for (int attempt = 0; ; attempt++)
        {
            try { File.Move(tmp, path, true); return; }
            catch (UnauthorizedAccessException) when (attempt < 4) { Thread.Sleep(50); }
            catch (IOException) when (attempt < 4) { Thread.Sleep(50); }
        }
    }

    /// <summary>Sets keys in the file: a key's line is rewritten in place, new keys go to the end, every other line stays.
    /// A file that cannot be read is never rewritten (StoreUnreadableException): only a missing one starts new.</summary>
    public static void WriteIni(string path, IReadOnlyDictionary<string, string> updates)
    {
        var text = ReadStoreText(path);
        var lines = text != null ? Py.Lines(text).ToList()
                                 : new List<string> { "# Uncharted PC settings (the launcher and the in-game menu, Insert or L3+R3)" };
        var outLines = new List<string>(); var seen = new HashSet<string>();
        foreach (var line in lines)
        {
            string? key = line.Contains('=') && !line.TrimStart().StartsWith('#') ? line[..line.IndexOf('=')].Trim() : null;
            if (key != null && updates.ContainsKey(key))
            {
                if (seen.Add(key)) outLines.Add($"{key}={updates[key]}");
            }
            else outLines.Add(line);
        }
        foreach (var (k, v) in updates) if (!seen.Contains(k)) outLines.Add($"{k}={v}");
        WriteAtomic(path, string.Join("\n", outLines) + "\n");
    }

    /// <summary>The options' values: the store's over the defaults (a value the option does not know: its default).</summary>
    public static Dictionary<string, string> Load(string path)
    {
        var stored = ReadIni(path); var values = Defaults();
        foreach (var o in Options)
            if (stored.TryGetValue(o.Key, out var raw) && o.Normal(raw) is { } v) values[o.Key] = v;
        return values;
    }

    /// <summary>The launcher's settings (its names and types) as store values; options it does not hold are left out.</summary>
    public static Dictionary<string, string> FromLauncher(JsonObject settings)
    {
        var values = new Dictionary<string, string>();
        foreach (var o in Options)
        {
            if (!settings.TryGetPropertyValue(o.Launcher, out var node)) continue;
            object? value = Plain(node);
            if (o.Key == "hdr")
                value = value is "on" or true or "1" ? "1" : "0";
            else if (o.Key == "perf_display" && value is bool b)
                value = b ? "fps" : "off";
            if (o.Normal(value) is { } v) values[o.Key] = v;
        }
        return values;
    }

    /// <summary>Store values under the launcher's names, in the type of the launcher's default (bool or str).</summary>
    public static JsonObject ToLauncher(IReadOnlyDictionary<string, string> values, JsonObject launcherDefaults)
    {
        var s = new JsonObject();
        foreach (var o in Options)
        {
            if (!values.TryGetValue(o.Key, out var value) || !launcherDefaults.ContainsKey(o.Launcher)) continue;
            if (o.Key == "hdr") s[o.Launcher] = value == "1" ? "on" : "off";
            else if (o.Key == "perf_display") s[o.Launcher] = value != "off";
            else if (IsBool(launcherDefaults[o.Launcher])) s[o.Launcher] = value == "1";
            else s[o.Launcher] = value;
        }
        return s;
    }

    /// <summary>Once (a store without settings_version, or an older one): the launcher's saved settings become the
    /// store's values. Returns whether the file was written. A store that cannot be read throws
    /// (StoreUnreadableException): it is not migrated now, and nothing is written over it.</summary>
    public static bool Migrate(string path, JsonObject settings)
    {
        var stored = ReadIni(path);
        if (stored.TryGetValue(VersionKey, out var ver) && int.TryParse(ver.Trim(), out var n) && n >= StoreVersion) return false;
        var updates = FromLauncher(settings);
        if (updates.TryGetValue("perf_display", out var pd) && pd == "fps" && stored.TryGetValue("show_fps_graph", out var g) && g == "1")
            updates["perf_display"] = "full";
        updates[VersionKey] = StoreVersion.ToString();
        WriteIni(path, updates);
        return true;
    }

    public static bool IsBool(JsonNode? n) => n is JsonValue v && v.TryGetValue<bool>(out _);

    /// <summary>A JSON value as Python would hold it: bool, string, number (double), or null.</summary>
    public static object? Plain(JsonNode? n)
    {
        if (n is not JsonValue v) return n?.ToJsonString();
        if (v.TryGetValue<bool>(out var b)) return b;
        if (v.TryGetValue<string>(out var s)) return s;
        if (v.TryGetValue<long>(out var l)) return l;
        if (v.TryGetValue<double>(out var d)) return d;
        return v.ToString();
    }
}
