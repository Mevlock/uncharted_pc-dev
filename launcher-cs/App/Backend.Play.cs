// SPDX-License-Identifier: GPL-3.0-or-later
using System.Text.Json.Nodes;
using Uncharted.Logic;

namespace Uncharted.Launcher;

/// <summary>Play, Prepare, Stop and the game's output (uncharted_launcher.py play / read_output / drain_once).</summary>
public sealed partial class Backend
{
    GameRun? run;
    RunWatch? watch;
    StreamWriter? runLog;
    string? statusText, statusKind, prepText;
    const int MaxLogLines = 6000;

    void RegisterPlay()
    {
        On("play", m => Play((string?)m["game"], (bool?)m["prepare"] ?? false, (bool?)m["collection"] ?? false, (bool?)m["bench"] ?? false));
        On("stop", _ => run?.Stop());
        On("prepAgain", _ =>
        {
            if (run != null) return;
            string start;
            lock (gate) { start = GameFiles.Str(ls.S, "start"); Shaders.ForgetPreparation(paths, ls.S, start); }
            Play(null, true, false);
        });
    }

    void Status(string? text, string kind = "gold") { statusText = text; statusKind = kind; }

    // The speed check (Help page): the game started with BB_FPS_LOG=1, its 5-second frame rate lines collected.
    readonly List<(double Fps, double Worst)> benchSamples = new();
    bool benchmarking;
    static readonly System.Text.RegularExpressions.Regex FpsLine = new(@"^Frame rate: ([\d.]+) FPS, slowest frame ([\d.]+) ms");

    void Play(string? game, bool prepare, bool collection, bool bench = false)
    {
        JsonObject s; string start;
        lock (gate)
        {
            if (run != null) return;
            if (collection) game = "u1";   // Uncharted 1's executable with the collection's menu
            if (game != null && Tables.GameKeys.Contains(game)) ls.S["start"] = game;
            start = GameFiles.Str(ls.S, "start");
            if (prepare && Shaders.List(paths, start) == null) { Toast("There is no shader list for this game yet."); return; }
            var unsupported = GameFiles.UnsupportedVersion(ls.S, start);
            if (prepare && unsupported.Length > 0) { Toast($"Shader preparation is not available for this copy of the game (version {unsupported})."); return; }
            ls.SaveQuiet();
            var folder = GameFiles.GameFolder(ls.S, start);
            if (folder.Length == 0 || !Directory.Exists(folder)) { Toast("Choose the game folder with eboot.bin.", "error"); Go("game"); return; }
            if (!GameFiles.Available(ls.S, start)) { Toast("This game is not in the chosen folder.", "error"); return; }
            s = ls.S;
        }
        Send(new JsonObject { ["t"] = "logset", ["text"] = "" });
        Dictionary<string, string> env;
        bool closing;
        string header;
        lock (gate)
        {
            env = GameEnv.Build(paths, s, null, vramMib);
            if (collection) env.Remove("BB_SKIP_COLLECTION_MENU");
            if (prepare)
            {
                env["BB_PREPARE_ONLY"] = "1";
                bench = false;
                env.TryAdd("BB_VARIANT_SHIP", Shaders.List(paths, start)!.Value.Ship);
            }
            if (bench) env["BB_FPS_LOG"] = "1";
            closing = ls.On("close_on_play") && !prepare && !bench;
            header = GameEnv.LogHeader(paths, s, version);
        }
        var (logDir, _) = GameEnv.LogLocation(paths, s);
        string? logFile = null;
        try
        {
            if (closing)
            {
                // The game writes into last_run.log itself: a pipe nobody reads once the launcher is gone would stop the
                // scripts at their next print (a game switch, an in-game restart).
                using (var w = GameEnv.OpenRunLog(logDir)) GameEnv.WriteLogText(w, header);
                logFile = Path.Combine(logDir, "last_run.log");
            }
            else
            {
                runLog = GameEnv.OpenRunLog(logDir);
                GameEnv.WriteLogText(runLog, header);
            }
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { runLog = null; logFile = null; }
        try { run = GameRun.Start(paths, env, logFile); }
        catch (Exception e)
        {
            AppendLog("Could not start: " + e.Message + "\n");
            runLog?.Dispose(); runLog = null;
            return;
        }
        watch = new RunWatch(Tables.GameTitle(start), prepare);
        prepText = prepare ? "Preparing shaders…" : null;
        Status(prepare ? "Preparing shaders…" : "Preparing the game; it opens in its own window…");
        AppendLog(header);
        benchmarking = bench;
        lock (benchSamples) benchSamples.Clear();
        run.OnLine += OnGameLine;
        run.OnExit += code => OnGameExit(code, start);
        run.Begin();
        SendState();
        if (closing) _ = Task.Delay(5000).ContinueWith(_ => RequestClose());
    }

    void OnGameLine(string line)
    {
        if (benchmarking && FpsLine.Match(line) is { Success: true } fm)
        {
            lock (benchSamples) benchSamples.Add((double.Parse(fm.Groups[1].Value, Py.Inv), double.Parse(fm.Groups[2].Value, Py.Inv)));
            Send(new JsonObject { ["t"] = "bench", ["live"] = true, ["fps"] = fm.Groups[1].Value });
        }
        var w = watch;
        if (w == null) return;
        bool forLog;
        lock (w) forLog = w.Line(line);
        if (forLog)
        {
            try { if (runLog != null) lock (runLog) GameEnv.WriteLogText(runLog, line); } catch { }
            if (!closed) AppendLog(line);
        }
        if (closed) return;
        if (w.Status != null) Status(w.Status);
        if (w.PrepText != null) prepText = w.PrepText;
        if (w.Status != null || w.PrepText != null) Send(new JsonObject
        {
            ["t"] = "run", ["status"] = statusText, ["prep"] = prepText, ["percent"] = w.PrepPercent, ["entered"] = w.Entered,
        });
    }

    void OnGameExit(int code, string start)
    {
        var w = watch!;
        if (benchmarking)
        {
            benchmarking = false;
            List<(double Fps, double Worst)> b; lock (benchSamples) b = benchSamples.ToList();
            // (the first window holds the start: the title or loading screens; left out when there are others)
            var use = b.Count > 2 ? b.Skip(1).ToList() : b;
            Send(new JsonObject
            {
                ["t"] = "bench", ["done"] = true, ["windows"] = use.Count,
                ["avg"] = use.Count > 0 ? Math.Round(use.Average(x => x.Fps), 1) : null,
                ["low"] = use.Count > 0 ? Math.Round(use.Min(x => x.Fps), 1) : null,
                ["worst"] = use.Count > 0 ? Math.Round(use.Max(x => x.Worst), 1) : null,
            });
        }
        var stopping = run?.Stopping ?? false;
        try { runLog?.Dispose(); } catch { }
        runLog = null;
        run?.Dispose(); run = null;
        if (closed) return;
        AppendLog($"\n— the game exited (code {code}) —\n");
        var exit = w.ExitStatus(code, stopping, out var crashed);
        Status(exit?.Text, exit?.Kind ?? "muted");
        if (exit == null) statusText = null;
        prepText = null;
        lock (gate)
        {
            ls.ReadStore();   // options changed in the game's menu: shown here, kept
            if (Controls.ImportGameControls(paths, ls.S).Count > 0)
            {
                ls.SaveQuiet();
                try { Controls.WriteInputIni(paths, ls.S); } catch { }
            }
        }
        watch = null;
        SendState();
        if (crashed) Send(new JsonObject { ["t"] = "crashed", ["text"] = statusText });
        if (crashed && !w.Entered && !w.Preparing) OfferRollback();
        if (w.Preparing) NextPreparation(code, stopping);
        // (status lines are one-shot: the next state shows the plain ready line again)
        statusText = null; statusKind = null;
    }

    void AppendLog(string text) => Send(new JsonObject { ["t"] = "log", ["text"] = text, ["max"] = MaxLogLines });
}
