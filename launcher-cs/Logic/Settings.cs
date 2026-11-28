// SPDX-License-Identifier: GPL-3.0-or-later
// Port of uncharted_launcher.py: the launcher's settings (settings.json: load_settings, reset_settings, collect) and
// the controls (input.ini: key_bindings, import_game_controls, write_input_ini).
using System.Text.Encodings.Web;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace Uncharted.Logic;

public sealed class LauncherSettings
{
    public readonly Paths P;
    /// <summary>The settings, as the Python launcher keeps them (its names and types; unknown keys kept).</summary>
    public JsonObject S;
    /// <summary>The options as the store had them when the launcher last read or wrote it.</summary>
    public Dictionary<string, string> StoreSeen;
    /// <summary>Why bbport.ini could not be read at Load (null: it was read, or there was none).</summary>
    public string? StoreProblem { get; private init; }

    public static JsonObject AppDefaults => (JsonObject)Tables.Launcher["app_defaults"]!.DeepClone();

    LauncherSettings(Paths p, JsonObject s) { P = p; S = s; StoreSeen = Store.FromLauncher(s); Baseline = (JsonObject)s.DeepClone(); }

    /// <summary>The settings as this launcher last read or wrote them: Save writes only what changed since (merged into
    /// the file as it is then), so another launcher's changes in between are kept.</summary>
    JsonObject Baseline;
    /// <summary>Why settings.json could not be read at Load (held, access denied): this session then never writes it
    /// (null: read, or there was none).</summary>
    public string? Unreadable { get; private set; }
    /// <summary>A settings file that was there but no JSON: kept under this name, the defaults used.</summary>
    public string? KeptBroken { get; private set; }

    static readonly JsonSerializerOptions Indent2 = new()
    {
        WriteIndented = true, IndentSize = 2, Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping, NewLine = "\n",
    };

    /// <summary>settings.json: {} when there is none. One that is there but cannot be read (another program holding
    /// it) is tried again for half a second, then IOException: never taken for the defaults, which the next save would
    /// write over the player's. One that is no JSON object: JsonException.</summary>
    public static JsonObject ReadJson(string path, int tries = 10)
    {
        for (int attempt = 1; ; attempt++)
        {
            string text;
            try { text = File.ReadAllText(path); }   // (utf-8, a BOM skipped: utf-8-sig)
            catch (Exception e) when (e is FileNotFoundException or DirectoryNotFoundException) { return new JsonObject(); }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
                if (attempt >= tries) throw new IOException($"{Path.GetFileName(path)} could not be read ({e.Message})", e);
                Thread.Sleep(50);
                continue;
            }
            return ParseObject(text);
        }
    }

    /// <summary>A settings file's text as a JSON object, as Python's json.loads takes it: a key written twice (a hand
    /// edit) has its last value. (JsonNode.Parse would throw on the first look at such an object, outside any check:
    /// the launcher would not start.) Text that is no JSON object: JsonException.</summary>
    public static JsonObject ParseObject(string text)
    {
        using var doc = JsonDocument.Parse(text);
        return Copy(doc.RootElement) as JsonObject ?? throw new JsonException("not a JSON object");
    }

    static JsonNode? Copy(JsonElement e) => e.ValueKind switch
    {
        JsonValueKind.Object => Fill(new JsonObject(), e),
        JsonValueKind.Array => new JsonArray(e.EnumerateArray().Select(Copy).ToArray()),
        JsonValueKind.Null => null,
        _ => JsonNode.Parse(e.GetRawText()),
    };

    static JsonObject Fill(JsonObject o, JsonElement e)
    {
        foreach (var p in e.EnumerateObject()) o[p.Name] = Copy(p.Value);   // (the last of a repeated key wins)
        return o;
    }

    /// <summary>settings.json as Load takes it: unreadable (said in `unreadable`) or broken (kept aside, said in
    /// `kept`) give {}.</summary>
    static JsonObject LoadJson(string path, out string? unreadable, out string? kept)
    {
        unreadable = kept = null;
        try { return ReadJson(path); }
        catch (IOException e) { unreadable = e.Message; return new JsonObject(); }
        catch (JsonException)
        {
            // (no JSON: nothing in it can be used, so it starts again with the defaults, the file kept for the player)
            var aside = path + $".broken-{DateTime.Now:yyyyMMdd-HHmmss}";
            try { File.Copy(path, aside, true); kept = aside; } catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
            return new JsonObject();
        }
    }

    /// <summary>load_settings(): the saved settings over the defaults, the store's option values over both.</summary>
    public static LauncherSettings Load(Paths p)
    {
        var saved = LoadJson(p.ConfigFile, out var unreadable, out var kept);
        var raw = (JsonObject)saved.DeepClone();   // (the file as read, before the changes made here at the start)
        if (saved.Count > 0 && !saved.ContainsKey("mouse_camera_vertical"))
        {
            string? Scaled(string key, double factor, double low, double high)
            {
                if (!saved.TryGetPropertyValue(key, out var n) || n == null) return null;
                double? v = Store.Plain(n) switch { string t => Py.Float(t), long l => l, double d => d, bool b => b ? 1 : 0, _ => null };
                return v == null ? null : Py.Fixed(Py.Clamp(low, high, v.Value * factor), 2);
            }
            if (Scaled("mouse_sensitivity", 2.8, 0.1, 10.0) is { } a) saved["mouse_sensitivity"] = a;
            if (Scaled("mouse_aim_sensitivity", 0.6, Controls.RatioMin, Controls.RatioMax) is { } b) saved["mouse_aim_sensitivity"] = b;
            saved["mouse_camera_vertical"] = "2.0";
        }
        // (never from a settings file that could not be read: an empty one would mark the store migrated without them)
        if (unreadable == null)
            try { Store.Migrate(p.IniPath, saved); } catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        var defaults = AppDefaults;
        var s = (JsonObject)defaults.DeepClone();
        foreach (var (k, v) in saved) s[k] = v?.DeepClone();
        // (a store that cannot be read: the saved copies stand for this session; nothing is written over the store
        // but the options changed here, WriteStore)
        string? storeProblem = null;
        try { foreach (var (k, v) in Store.ToLauncher(Store.Load(p.IniPath), defaults)) s[k] = v?.DeepClone(); }
        catch (StoreUnreadableException e) { storeProblem = e.Message; }
        s["portable"] = p.Portable;
        var ls = new LauncherSettings(p, s) { StoreProblem = storeProblem, Unreadable = unreadable, KeptBroken = kept };
        // What the start changed against the file (the older mouse settings scaled, the store's values, which win)
        // counts as changed here: the first save writes it. A key only the defaults give stays unchanged.
        foreach (var (k, v) in s)
        {
            var inRaw = raw.TryGetPropertyValue(k, out var r);
            if (inRaw ? !JsonNode.DeepEquals(r, v) : saved.ContainsKey(k)) ls.Baseline.Remove(k);
        }
        // (the controls the in-game menu changed differ from Baseline: the merge writes them)
        if (Controls.ImportGameControls(p, s).Count > 0)
        {
            try { ls.WriteJson(); Controls.WriteInputIni(p, s); }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        }
        ls.StoreSeen = Store.FromLauncher(s);
        return ls;
    }

    /// <summary>json.dumps(s, indent=2) + newline, written as the Python launcher's text-mode file does (CRLF on Windows).</summary>
    public static string Serialize(JsonObject s) => (s.ToJsonString(Indent2) + "\n").Replace("\n", Environment.NewLine);

    /// <summary>settings.json written: the keys this launcher changed since it last read or wrote the file, over the
    /// file as it is now (another launcher's changes in between stay, and are taken here too). The options' copies
    /// (the store's keys) are always this launcher's: the store is where they live. whole: S as it is (a new place
    /// for the file). Throws when the file could not be read at Load (this session never writes it) or now.</summary>
    void WriteJson(bool whole = false)
    {
        if (Unreadable != null) throw new IOException("the launcher's settings file was not read at the start, so it is not written over: " + Unreadable);
        Directory.CreateDirectory(Path.GetDirectoryName(P.ConfigFile)!);
        if (!whole)
        {
            JsonObject file;
            try { file = ReadJson(P.ConfigFile); }
            catch (JsonException) { file = new JsonObject(); }   // (no JSON now: nothing in it to keep)
            bool Changed(string k) => S.TryGetPropertyValue(k, out var a) != Baseline.TryGetPropertyValue(k, out var b) || !JsonNode.DeepEquals(a, b);
            foreach (var (k, v) in file.ToList())
            {
                if (Changed(k) || Store.ByLauncher.ContainsKey(k) || k == "portable") continue;
                if (!S.TryGetPropertyValue(k, out var mine) || !JsonNode.DeepEquals(mine, v)) S[k] = v?.DeepClone();
            }
        }
        Store.WriteAtomic(P.ConfigFile, Serialize(S));
        Baseline = (JsonObject)S.DeepClone();
    }

    /// <summary>collect(): settings.json written, and the options changed here written to the store.</summary>
    public void Save() => Save(false);

    void Save(bool whole)
    {
        Exception? json = null;
        try { WriteJson(whole); } catch (Exception e) when (e is IOException or UnauthorizedAccessException or JsonException) { json = e; }
        // (the store is its own file: the options changed here are written also when settings.json is not)
        try { WriteStore(); } catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        if (json != null) throw json as IOException ?? new IOException(json.Message, json);
    }

    /// <summary>Save that never throws (a locked settings file: the window keeps working).</summary>
    public void SaveQuiet() { try { Save(); } catch (Exception e) when (e is IOException or UnauthorizedAccessException) { } }

    public void WriteStore()
    {
        var now = Store.FromLauncher(S);
        var changed = now.Where(kv => !StoreSeen.TryGetValue(kv.Key, out var seen) || seen != kv.Value).ToDictionary(kv => kv.Key, kv => kv.Value);
        if (changed.Count == 0) return;
        Store.WriteIni(P.IniPath, changed);
        foreach (var (k, v) in changed) StoreSeen[k] = v;
    }

    /// <summary>read_store(): what the in-game menu changed in the store since the launcher last looked. Returns the
    /// launcher keys that changed.</summary>
    public List<string> ReadStore()
    {
        JsonObject fresh;
        try { fresh = Store.ToLauncher(Store.Load(P.IniPath), AppDefaults); }
        catch (StoreUnreadableException) { return new(); }   // (not read now: the next look takes the changes)
        var seen = Store.FromLauncher(fresh);
        var changed = new List<string>();
        foreach (var (key, value) in fresh)
        {
            var o = Store.ByLauncher[key];
            StoreSeen.TryGetValue(o.Key, out var a); seen.TryGetValue(o.Key, out var b);
            if (a == b) continue;
            StoreSeen[o.Key] = b!;
            S[key] = value?.DeepClone();
            changed.Add(key);
        }
        return changed;
    }

    /// <summary>reset_settings(): every option outside RESET_KEEP back to its default.</summary>
    public void Reset()
    {
        var keep = Tables.Strings("reset_keep").ToHashSet();
        foreach (var (k, v) in AppDefaults)
            if (!keep.Contains(k)) S[k] = v?.DeepClone();
    }

    /// <summary>Moves the settings between %APPDATA% and launcher_settings.json next to the launcher. Throws on failure
    /// (the old place is kept then).</summary>
    public void SetPortable(bool on)
    {
        if (on == P.Portable) return;
        var old = P.ConfigFile;
        P.ConfigFile = on ? P.PortableFile : P.AppDataConfigFile;
        try
        {
            if (Unreadable != null) throw new IOException("the launcher's settings file could not be read at the start: " + Unreadable);
            S["portable"] = on;
            Save(true);
            if (!on) File.Delete(P.PortableFile);
        }
        catch
        {
            P.ConfigFile = old; S["portable"] = !on;
            throw;
        }
    }

    public string Get(string key) => GameFiles.Str(S, key);
    public bool On(string key) => S.TryGetPropertyValue(key, out var n) && Store.Plain(n) is bool b ? b : Get(key) is "1" or "True" or "true";
}

public static class Controls
{
    public const double SensMin = 0.1, SensMax = 10.0, RatioMin = 0.25, RatioMax = 4.0, CameraVerticalMax = 8.0;
    public const int WalkMin = 50, WalkMax = 100;

    static Dictionary<string, string>? defaultKeys, defaultPad;
    public static Dictionary<string, string> DefaultKeys => defaultKeys ??= BuildDefaultKeys();
    public static Dictionary<string, string> DefaultPad => defaultPad ??= Tables.Rows("button_actions").ToDictionary(r => r[0], r => r[3]);

    static Dictionary<string, string> BuildDefaultKeys()
    {
        var d = new Dictionary<string, string>();   // (insertion order = the order input.ini lists them)
        foreach (var r in Tables.Rows("button_actions")) d[r[0]] = r[2];
        foreach (var r in Tables.Rows("stick_actions")) d[r[0]] = r[2];
        var m = Tables.Strings("menu_action"); d[m[0]] = m[2];
        return d;
    }

    static JsonObject Obj(JsonObject s, string key) => s.TryGetPropertyValue(key, out var n) && n is JsonObject o ? o : new JsonObject();

    static double? Num(JsonObject s, string key) =>
        s.TryGetPropertyValue(key, out var n) ? Store.Plain(n) switch { string t => Py.Float(t), long l => l, double d => d, bool b => b ? 1 : 0, _ => null } : null;

    public static string MouseSensitivity(JsonObject s) =>
        Num(s, "mouse_sensitivity") is { } v ? Py.Fixed(Py.Clamp(SensMin, SensMax, v), 2) : "2.80";

    public static string MouseRatio(JsonObject s, string key, double top = RatioMax)
    {
        if (Num(s, key) is { } v) return Py.Fixed(Py.Clamp(RatioMin, top, v), 2);
        var d = LauncherSettings.AppDefaults[key];
        return Py.Fixed(Py.Float(d?.ToString() ?? "1.0") ?? 1.0, 2);
    }

    static int Clamp(JsonObject s, string key, int fallback, int low, int high)
    {
        var v = s.ContainsKey(key) ? Num(s, key) : fallback;
        if (v is not { } d || double.IsNaN(d) || double.IsInfinity(d)) return fallback;
        return Math.Min(high, Math.Max(low, (int)Math.Truncate(d)));
    }
    public static int VibrationStrength(JsonObject s) => Clamp(s, "pad_vibration_strength", 100, 0, 100);
    public static int WalkSpeed(JsonObject s) => Clamp(s, "walk_speed", 65, WalkMin, WalkMax);

    /// <summary>Every action's keys ("A|B"): the player's own, else the defaults; a late action's default key that the
    /// player already gave to something else stays theirs.</summary>
    public static Dictionary<string, string> KeyBindings(JsonObject s)
    {
        var saved = Obj(s, "key_bindings");
        var keys = new Dictionary<string, string>(DefaultKeys);
        foreach (var (a, v) in saved) keys[a] = v?.ToString() ?? "";
        var late = Tables.Strings("late_actions").Append(Tables.Strings("menu_action")[0]).ToList();
        var taken = new HashSet<string>();
        foreach (var (a, v) in keys)
            if (!late.Contains(a) || saved.ContainsKey(a))
                foreach (var k in v.Split('|')) taken.Add(k.Trim());
        foreach (var action in late)
            if (!saved.ContainsKey(action))
                keys[action] = string.Join('|', DefaultKeys[action].Split('|').Where(k => !taken.Contains(k)));
        return keys;
    }

    static bool Flag(JsonObject s, string key, bool dflt) =>
        s.TryGetPropertyValue(key, out var n) ? Store.Plain(n) switch { bool b => b, string t => t.Length > 0, long l => l != 0, double d => d != 0, null => false, _ => true } : dflt;

    /// <summary>input.ini written by the in-game menu: its settings taken into the launcher's. Returns the keys taken
    /// ([] when the launcher wrote the file last).</summary>
    public static List<string> ImportGameControls(Paths p, JsonObject s)
    {
        string[] lines;
        try { lines = Py.Lines(File.ReadAllText(p.InputIniPath, new System.Text.UTF8Encoding(false, true))); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or System.Text.DecoderFallbackException) { return new(); }
        if (lines.Length == 0 || lines[0].Trim() != (string)Tables.Launcher["game_controls_header"]!) return new();
        var keys = (JsonObject)Obj(s, "key_bindings").DeepClone();
        var pad = (JsonObject)Obj(s, "pad_bindings").DeepClone();
        var buttons = Tables.Rows("pad_buttons").Select(r => r[0]).ToHashSet();
        var switches = Tables.Strings("game_controls_switches"); var values = Tables.Strings("game_controls_values");
        var taken = new List<string>();
        foreach (var line in lines.Skip(1))
        {
            var i = line.IndexOf('=');
            if (i < 0) continue;
            string key = line[..i].Trim(), value = line[(i + 1)..].Trim();
            if (key.StartsWith("key.") && DefaultKeys.ContainsKey(key[4..]))
            {
                if (value == DefaultKeys[key[4..]]) keys.Remove(key[4..]); else keys[key[4..]] = value;
            }
            else if (key.StartsWith("pad.") && DefaultPad.ContainsKey(key[4..]) && buttons.Contains(value))
            {
                if (value == DefaultPad[key[4..]]) pad.Remove(key[4..]); else pad[key[4..]] = value;
            }
            else if (switches.Contains(key)) { s[key] = value == "1"; taken.Add(key); }
            else if (values.Contains(key)) { s[key] = value; taken.Add(key); }
        }
        s["key_bindings"] = keys; s["pad_bindings"] = pad;
        taken.Add("key_bindings"); taken.Add("pad_bindings");
        return taken;
    }

    /// <summary>input.ini: the keyboard, mouse and controller bindings the game reads at start. Returns its path.</summary>
    public static string WriteInputIni(Paths p, JsonObject s)
    {
        var keys = KeyBindings(s);
        var pad = new Dictionary<string, string>(DefaultPad);
        foreach (var (a, v) in Obj(s, "pad_bindings")) pad[a] = v?.ToString() ?? "";
        var lines = new List<string>
        {
            "# Uncharted controls (written by the launcher, Controls page)",
            $"mouse_look={(Flag(s, "mouse_look", true) ? 1 : 0)}",
            $"mouse_sensitivity={MouseSensitivity(s)}",
            $"mouse_aim_sensitivity={MouseRatio(s, "mouse_aim_sensitivity")}",
            $"mouse_vertical={MouseRatio(s, "mouse_vertical")}",
            $"mouse_camera_vertical={MouseRatio(s, "mouse_camera_vertical", CameraVerticalMax)}",
            $"mouse_invert_y={(Flag(s, "mouse_invert_y", false) ? 1 : 0)}",
            $"pad_invert_y={(Flag(s, "pad_invert_y", false) ? 1 : 0)}",
            $"pad_vibration={(Flag(s, "pad_vibration", true) ? 1 : 0)}",
            $"pad_vibration_strength={VibrationStrength(s)}",
            $"walk_speed={WalkSpeed(s)}",
        };
        lines.AddRange(DefaultKeys.Keys.Select(a => $"key.{a}={(keys.TryGetValue(a, out var k) ? k : "")}"));
        lines.AddRange(DefaultPad.Keys.Select(a => $"pad.{a}={(pad.TryGetValue(a, out var b) ? b : "none")}"));
        var path = p.InputIniPath;
        Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(path))!);
        // (the Python launcher's write_atomic: open(..., 'w') = the platform's newlines, CRLF on Windows)
        Store.WriteAtomic(path, string.Join(Environment.NewLine, lines) + Environment.NewLine);
        return path;
    }
}
