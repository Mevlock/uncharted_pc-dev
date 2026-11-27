// SPDX-License-Identifier: GPL-3.0-or-later
// The Help page's speed check through the game's own benchmark (BB_BENCHMARK=1, docs/BENCHMARK.md of the port): the
// game jumps to its benchmark scene in practice mode (no save needed), turns the camera once round for 60 s, writes
// <saves folder>/benchmarks/<YYYY-MM-DD_HHMMSS>_u<game>.json and quits. Exit codes: 0 done, 60 shaders not prepared,
// 61 the scene not reached, 62 no such scene, 63 checkpoint jumps not in this release. A port without the benchmark
// (an older release) gets the frame-rate-line speed check (SpeedCheck).
using System.Text;
using System.Text.Json.Nodes;

namespace Uncharted.Logic;

public sealed record BenchRun(string File, JsonObject Json)
{
    public string Scene => (string?)Json["scene"] ?? "";
    public string Task => (string?)Json["task_id"] ?? "";
    public string SettingsKey => (string?)Json["settings_key"] ?? "";
    public string Time => (string?)Json["time"] ?? "";
    public bool Done => (string?)Json["result"] == "done";
}

public static class Benchmarks
{
    /// <summary>The game's default scene (BB_BENCHMARK=1 picks it): the Help page names it.</summary>
    public static string? SceneName(string game) => game switch
    {
        "u1" => "Uncharted 1: the jungle (chapter 2)", "u2" => "Uncharted 2: the museum (chapter 2)", "u3" => "Uncharted 3: the market (chapter 2)", _ => null,
    };

    static readonly Dictionary<string, (DateTime, bool)> supportCache = new();

    /// <summary>True when this port's game has the benchmark: its program files name BB_BENCHMARK (looked up once per
    /// file version). UNCHARTED_BENCHMARK=1/0 decides instead (tests).</summary>
    public static bool Supported(Paths p)
    {
        if (p.GetEnv("UNCHARTED_BENCHMARK") is { Length: > 0 } force) return force == "1";
        var bin = Path.Combine(p.PortDir, "bin");
        if (!Directory.Exists(bin)) return false;
        var marker = Encoding.ASCII.GetBytes("BB_BENCHMARK");
        foreach (var f in Directory.EnumerateFiles(bin).Where(f => f.EndsWith(".exe", StringComparison.OrdinalIgnoreCase) || f.EndsWith(".dll", StringComparison.OrdinalIgnoreCase)))
        {
            var stamp = File.GetLastWriteTimeUtc(f);
            lock (supportCache)
                if (supportCache.TryGetValue(f, out var c) && c.Item1 == stamp) { if (c.Item2) return true; continue; }
            bool has;
            try { has = File.ReadAllBytes(f).AsSpan().IndexOf(marker) >= 0; }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { has = false; }
            lock (supportCache) supportCache[f] = (stamp, has);
            if (has) return true;
        }
        return false;
    }

    public static string Folder(string userDir) => Path.Combine(userDir, "benchmarks");

    /// <summary>The results files, newest first (unreadable ones left out).</summary>
    public static List<BenchRun> Runs(string userDir)
    {
        var dir = Folder(userDir);
        var list = new List<BenchRun>();
        if (!Directory.Exists(dir)) return list;
        foreach (var f in Directory.EnumerateFiles(dir, "*.json"))
        {
            try { if (JsonNode.Parse(File.ReadAllText(f)) is JsonObject o) list.Add(new BenchRun(f, o)); }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException or System.Text.Json.JsonException) { }
        }
        return list.OrderByDescending(r => r.Time, StringComparer.Ordinal).ThenByDescending(r => Path.GetFileName(r.File), StringComparer.Ordinal).ToList();
    }

    /// <summary>The run a start made: the newest file of that game written since the start, or null.</summary>
    public static BenchRun? Since(string userDir, int gameNumber, DateTime startUtc) =>
        Runs(userDir).FirstOrDefault(r => File.GetLastWriteTimeUtc(r.File) >= startUtc.AddSeconds(-2) &&
                                          ((int?)r.Json["game"]?["number"] ?? gameNumber) == gameNumber);

    /// <summary>The newest earlier finished run of the same scene, checkpoint and settings (the game's own comparison).</summary>
    public static BenchRun? Previous(List<BenchRun> runs, BenchRun run) =>
        runs.FirstOrDefault(r => r.File != run.File && r.Done && r.Scene == run.Scene && r.Task == run.Task &&
                                 r.SettingsKey == run.SettingsKey && string.CompareOrdinal(r.Time, run.Time) < 0);

    /// <summary>What the Help page shows of a run.</summary>
    public static JsonObject Summary(BenchRun r)
    {
        var s = r.Json["settings"] as JsonObject;
        string Set(string k) => s?[k]?.ToString() ?? "";
        var settings = string.Join(" · ", new[]
        {
            Set("render_size"), Set("upscaler"), Set("frame_generation") is { Length: > 0 } fg && fg != "off" ? "frame generation " + fg : "",
            Set("fps_limit") is { Length: > 0 } lim && lim != "0" ? "limit " + lim : "", Set("hdr") == "1" ? "HDR" : "",
        }.Where(x => x.Length > 0));
        return new JsonObject
        {
            ["file"] = Path.GetFileName(r.File), ["time"] = r.Time.Replace('T', ' '), ["result"] = (string?)r.Json["result"],
            ["scene"] = r.Scene, ["sceneName"] = (string?)r.Json["scene_name"] ?? r.Scene, ["checkpoint"] = (string?)r.Json["checkpoint"],
            ["avg"] = r.Json["avg_fps"]?.DeepClone(), ["low1"] = r.Json["low1_fps"]?.DeepClone(), ["low01"] = r.Json["low01_fps"]?.DeepClone(),
            ["worst"] = r.Json["worst_ms"]?.DeepClone(), ["over33"] = r.Json["frames_over_33ms"]?.DeepClone(), ["settings"] = settings,
            ["notComparable"] = ((int?)r.Json["frames_not_gameplay"] ?? 0) > 0, ["compiles"] = (int?)r.Json["shader_compiles"]?["in_play"] ?? 0,
        };
    }

    /// <summary>The player's words for a benchmark exit code (null: done).</summary>
    public static string? ExitText(int code) => code switch
    {
        0 => null,
        60 => "The benchmark needs the shaders prepared for this game first: nothing was measured. Prepare them, then run it again.",
        61 => "The benchmark scene was not reached (the game did not get to it in time). Nothing was measured; try again.",
        62 => "This game has no benchmark scene yet.",
        63 => "This version of the game cannot jump to the benchmark scene.",
        _ => $"The game ended before the benchmark finished (code {code}). Nothing was measured.",
    };
}
