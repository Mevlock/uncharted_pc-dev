// SPDX-License-Identifier: GPL-3.0-or-later
using System.Globalization;
using System.Text.Json.Nodes;

namespace Uncharted.Logic;

/// <summary>The launcher settings (settings.json) the page may set with its "set" command, each with the values it may
/// take: only what the page's own rows edit (app.js, music.js). Anything else (a picture's path, the window's place, a
/// key the page has no row for) is refused, so a script in the page could not point a setting at any file or program.
/// The options of the store (bbport.ini) have their own table (Store.ByLauncher) and are not in here.</summary>
public static class PageSettings
{
    static readonly HashSet<string> Bools = new()
    {
        "rail_wide", "notes_hide_after_update", "launcher_music", "prep_unknown_versions", "check_updates", "show_test_builds",
        "close_on_play", "play_main_menu", "mouse_look", "mouse_invert_y", "pad_invert_y", "pad_vibration",
    };
    static readonly Dictionary<string, (double Lo, double Hi)> Numbers = new()
    {
        ["mouse_sensitivity"] = (0.1, 10), ["mouse_aim_sensitivity"] = (0.25, 4), ["mouse_vertical"] = (0.25, 4),
        ["mouse_camera_vertical"] = (0.25, 8), ["walk_speed"] = (50, 100), ["pad_vibration_strength"] = (0, 100),
        ["launcher_music_volume"] = (0, 100),
    };
    static readonly HashSet<string> Folders = new() { "game_dir", "game_dir_u1", "game_dir_u2", "game_dir_u3", "user_dir" };
    const int MaxText = 4096;

    /// <summary>The keys the page may set (the tests check the page's rows against it).</summary>
    public static IEnumerable<string> Keys =>
        Bools.Concat(Numbers.Keys).Concat(Folders).Concat(new[] { "start", "launcher_text_size", "key_bindings", "pad_bindings", "extra_env" });

    /// <summary>True when the page may set key to value; why: the reason it may not.</summary>
    public static bool Accept(string key, JsonNode? value, out string? why)
    {
        why = null;
        var text = value is JsonValue v && v.TryGetValue<string>(out var t) ? t : null;
        if (Bools.Contains(key))
        {
            if (value is JsonValue b && b.TryGetValue<bool>(out _)) return true;
            why = "not true or false";
        }
        else if (Numbers.TryGetValue(key, out var range))
        {
            double n = double.NaN;
            if (value is JsonValue nv && !nv.TryGetValue<double>(out n) && text != null) double.TryParse(text, NumberStyles.Float, CultureInfo.InvariantCulture, out n);
            if (n >= range.Lo && n <= range.Hi) return true;
            why = $"not a number from {range.Lo} to {range.Hi}";
        }
        else if (Folders.Contains(key))
        {
            // (typed in the folder's field: empty, or a whole path; Browse sets it through the folder dialog)
            if (text != null && text.Length <= MaxText && !text.Any(char.IsControl) && (text.Trim().Length == 0 || Path.IsPathFullyQualified(text.Trim()))) return true;
            why = "not a folder's full path";
        }
        else if (key == "start")
        {
            if (text != null && Tables.GameKeys.Contains(text)) return true;
            why = "not a game";
        }
        else if (key == "launcher_text_size")
        {
            if (text is "" or "large" or "larger") return true;
            why = "not a text size";
        }
        else if (key is "key_bindings" or "pad_bindings")
        {
            if (value is JsonObject o && o.Count <= 256 && o.All(kv => kv.Key.Length <= 64 && kv.Value is JsonValue x && x.TryGetValue<string>(out var s) && s.Length <= 64))
                return true;
            why = "not a list of bindings";
        }
        else if (key == "extra_env")
        {
            if (text != null && text.Length <= MaxText && !text.Any(c => c is '\r' or '\n' or '\0')) return true;
            why = "not one line of variables";
        }
        else why = "not a setting the page sets";
        return false;
    }
}
