// SPDX-License-Identifier: GPL-3.0-or-later
using System.Globalization;
using System.Text;
using System.Text.Json.Nodes;

namespace Uncharted.Logic;

/// <summary>The tables generated from the Python (tools/export_options.py): options.json (scripts/port_options.py) and
/// launcher_tables.json (launcher/uncharted_launcher.py). Read once from the assembly.</summary>
public static class Tables
{
    static JsonObject? options, launcher;

    public static JsonObject OptionsJson => options ??= Read("options.json");
    public static JsonObject Launcher => launcher ??= Read("launcher_tables.json");

    static JsonObject Read(string name)
    {
        using var s = typeof(Tables).Assembly.GetManifestResourceStream(name)
                      ?? throw new InvalidOperationException(name + " is not in the build");
        using var r = new StreamReader(s, Encoding.UTF8);
        return (JsonObject)JsonNode.Parse(r.ReadToEnd())!;
    }

    public static string OptionsText()
    {
        using var s = typeof(Tables).Assembly.GetManifestResourceStream("options.json")!;
        using var r = new StreamReader(s, Encoding.UTF8);
        return r.ReadToEnd();
    }

    /// <summary>The three games: (key, title, subtitle "Uncharted 1 · 2007", executable).</summary>
    public static IReadOnlyList<(string Key, string Title, string Subtitle, string Exe)> Games =>
        games ??= Launcher["games"]!.AsArray().Select(g => ((string)g![0]!, (string)g[1]!, (string)g[2]!, (string)g[3]!)).ToList();
    static List<(string, string, string, string)>? games;

    public static readonly string[] GameKeys = { "u1", "u2", "u3" };

    public static string GameTitle(string key) => Games.FirstOrDefault(g => g.Key == key).Title ?? key;
    public static string GameExe(string key) => Games.First(g => g.Key == key).Exe;

    public static List<string> Strings(string name) => Launcher[name]!.AsArray().Select(n => (string)n!).ToList();
    public static List<List<string>> Rows(string name) =>
        Launcher[name]!.AsArray().Select(r => r!.AsArray().Select(n => n is null ? "" : n.ToString()).ToList()).ToList();
}

/// <summary>Python's ways of writing numbers and comparing versions, where the files must come out the same.</summary>
public static class Py
{
    public static readonly CultureInfo Inv = CultureInfo.InvariantCulture;

    /// <summary>float(text), or null (Python accepts surrounding spaces, a sign, exponent, inf/nan, underscores between digits).</summary>
    public static double? Float(string? text)
    {
        if (text == null) return null;
        var t = text.Trim();
        if (t.Contains('_'))
        {
            if (t.StartsWith('_') || t.EndsWith('_') || t.Contains("__")) return null;
            t = t.Replace("_", "");
        }
        var low = t.ToLowerInvariant().TrimStart('+', '-');
        if (low is "inf" or "infinity") return t.StartsWith('-') ? double.NegativeInfinity : double.PositiveInfinity;
        if (low == "nan") return double.NaN;
        if (t.Length == 0) return null;
        return double.TryParse(t, NumberStyles.Float, Inv, out var v) ? v : null;
    }

    /// <summary>f'{value:.Nf}'.</summary>
    public static string Fixed(double value, int digits)
    {
        if (double.IsPositiveInfinity(value)) return "inf";
        if (double.IsNegativeInfinity(value)) return "-inf";
        if (double.IsNaN(value)) return "nan";
        return value.ToString("F" + digits, Inv);   // (.NET rounds as Python does, and keeps "-0.00" as it does)
    }

    /// <summary>tuple(int(n) for n in re.findall(r'\d+', text)).</summary>
    public static List<long> VersionTuple(string? text)
    {
        var list = new List<long>();
        foreach (System.Text.RegularExpressions.Match m in System.Text.RegularExpressions.Regex.Matches(text ?? "", @"\d+"))
            list.Add(long.TryParse(m.Value, out var n) ? n : long.MaxValue);
        return list;
    }

    /// <summary>Python tuple comparison of two version tuples.</summary>
    public static int CompareTuples(IReadOnlyList<long> a, IReadOnlyList<long> b)
    {
        for (int i = 0; i < Math.Min(a.Count, b.Count); i++)
            if (a[i] != b[i]) return a[i].CompareTo(b[i]);
        return a.Count.CompareTo(b.Count);
    }

    /// <summary>min(high, max(low, v)) as Python does it: a NaN v gives low (max keeps its first argument unless the
    /// second is greater), an infinite one the nearer end.</summary>
    public static double Clamp(double low, double high, double v)
    {
        var m = v > low ? v : low;
        return m < high ? m : high;
    }

    /// <summary>str.split() (any whitespace, no empty parts).</summary>
    public static string[] Split(string? text) =>
        (text ?? "").Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries);

    /// <summary>str.splitlines() for the separators that occur in text files.</summary>
    public static string[] Lines(string text)
    {
        var lines = new List<string>();
        var cur = new StringBuilder();
        for (int i = 0; i < text.Length; i++)
        {
            char c = text[i];
            if (c is '\n' or '\r' or '\v' or '\f' or '\x1c' or '\x1d' or '\x1e' or '\x85' or '\u2028' or '\u2029')
            {
                if (c == '\r' && i + 1 < text.Length && text[i + 1] == '\n') i++;
                lines.Add(cur.ToString()); cur.Clear();
            }
            else cur.Append(c);
        }
        if (cur.Length > 0) lines.Add(cur.ToString());
        return lines.ToArray();
    }

    /// <summary>str.strip(): Python strips Unicode whitespace, as .NET Trim() does.</summary>
    public static string Strip(string? s) => (s ?? "").Trim();
}
