// SPDX-License-Identifier: GPL-3.0-or-later
// The languages the selected game copy has, for the Language option's list: scripts/game_languages.py --json (the one
// reader of the game's own language table, also used on its own), run through the package's Uncharted.exe --script
// (or python in a source tree), as the FSR 4 script is.
using System.Text.Json.Nodes;

namespace Uncharted.Logic;

public static class Languages
{
    /// <summary>One choice of the Language option this copy has: the PS4 system language (the option's value) and
    /// whether the game has its own voices for it in this copy (else it plays the English ones).</summary>
    public record Choice(string Value, bool Voices);

    static readonly string[] Executables = { "big3-ps4_Shipping.elf", "big2-ps4_Shipping.elf", "eboot.bin" };

    /// <summary>What the answer depends on: the folder, and the size and time of the program the reader reads and of
    /// the copy's parameters (another copy or another version in the same folder reads again). "" without a folder.</summary>
    public static string Stamp(string folder)
    {
        if (folder.Length == 0 || !Directory.Exists(folder)) return "";
        var parts = new List<string> { Path.GetFullPath(folder).ToLowerInvariant() };
        var exe = Executables.Select(n => Path.Combine(folder, n)).FirstOrDefault(File.Exists);
        foreach (var f in new[] { exe, Path.Combine(folder, "sce_sys", "param.sfo") })
        {
            if (f == null || !File.Exists(f)) { parts.Add("-"); continue; }
            var i = new FileInfo(f);
            parts.Add($"{i.Name}:{i.Length}:{i.LastWriteTimeUtc.Ticks}");
        }
        return string.Join("|", parts);
    }

    /// <summary>The reader's JSON as the option's choices: each row's PS4 system languages (the game's own rule gives
    /// one language several: English also for English (United Kingdom)), in the reader's order. Null when the text is
    /// not the reader's, or it found no language (the full list stays then).</summary>
    public static List<Choice>? Parse(string json)
    {
        try
        {
            if (JsonNode.Parse(json) is not JsonObject o || o["rows"] is not JsonArray rows) return null;
            var list = new List<Choice>();
            foreach (var r in rows)
            {
                if (r is not JsonObject row || row["system"] is not JsonArray system) return null;
                bool voices = row["speech"] is JsonValue v && v.TryGetValue<bool>(out var b) && b;
                foreach (var id in system)
                {
                    if (id is not JsonValue n || !n.TryGetValue<int>(out var number) || number < 0 || number > 63) return null;
                    if (!list.Any(c => c.Value == number.ToString())) list.Add(new Choice(number.ToString(), voices));
                }
            }
            return list.Count > 0 ? list : null;
        }
        catch (Exception e) when (e is System.Text.Json.JsonException or InvalidOperationException or FormatException) { return null; }
    }

    /// <summary>Runs the reader on the folder (a second or two: the caller keeps it off the page's thread and keeps
    /// the answer by Stamp). Null when the script is not there, does not finish in 60 s or gives no list; why goes to
    /// log. scriptOverride: tests.</summary>
    public static List<Choice>? Read(Paths p, string folder, Action<string> log, string? scriptOverride = null)
    {
        var script = scriptOverride ?? Path.Combine(p.PortDir, "scripts", "game_languages.py");
        if (!File.Exists(script)) { log("languages of the game copy: scripts/game_languages.py is not there (the full list is shown)"); return null; }
        string file, args;
        var tail = $"{WinProcess.Quote(folder)} --json";
        if (p.Frozen) { file = p.FrozenLauncher; args = $"--script {WinProcess.Quote(script)} {tail}"; }
        else { file = p.GetEnv("UNCHARTED_PYTHON") is { Length: > 0 } py ? py : "python"; args = $"{WinProcess.Quote(script)} {tail}"; }
        var env = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        foreach (System.Collections.DictionaryEntry e in Environment.GetEnvironmentVariables()) env[(string)e.Key] = (string?)e.Value ?? "";
        env["PYTHONUNBUFFERED"] = "1"; env["PYTHONUTF8"] = "1";
        try
        {
            using var proc = WinProcess.Start(file, args, p.PortDir, env, null);
            var read = Task.Run(() => { using var r = new StreamReader(proc.Output!); return r.ReadToEnd(); });
            if (!read.Wait(TimeSpan.FromSeconds(60)))
            {
                proc.Terminate();
                log("languages of the game copy: the reader did not finish in 60 s (the full list is shown)");
                return null;
            }
            var code = proc.WaitForExit();
            var list = code == 0 ? Parse(read.Result) : null;
            if (list == null) log($"languages of the game copy: the reader gave no list (code {code}; the full list is shown)");
            return list;
        }
        catch (Exception e) when (e is System.ComponentModel.Win32Exception or IOException or AggregateException)
        {
            log("languages of the game copy: " + e.Message + " (the full list is shown)");
            return null;
        }
    }
}
