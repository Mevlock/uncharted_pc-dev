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
        // The Help page's speed check: the game's own benchmark when this port has it (no save needed), else the
        // frame-rate-line check while the player plays ("quick": that one on purpose).
        On("bench", m =>
        {
            if ((bool?)m["quick"] != true && Benchmarks.Supported(paths)) Play(null, false, false, benchmark: true);
            else
            {
                if ((bool?)m["quick"] != true) Send(new JsonObject { ["t"] = "bench", ["note"] = "This version of the port has no built-in benchmark yet: the quick speed check runs instead (play or stand still, then close the game)." });
                Play(null, false, false, bench: true);
            }
        });
        On("bench.history", _ => SendBenchHistory(null));
        On("stop", _ => run?.Stop());
        On("prepAgain", _ =>
        {
            if (GameBusy) return;
            string start;
            lock (gate) { start = GameFiles.Str(ls.S, "start"); Shaders.ForgetPreparation(paths, ls.S, start); }
            Play(null, true, false);
        });
    }

    void Status(string? text, string kind = "gold") { statusText = text; statusKind = kind; }

    // The speed check (Help page): the game started with BB_FPS_LOG=1, its 5-second frame rate lines (Logic/SpeedCheck).
    SpeedCheck? speed;
    // The benchmark run (BB_BENCHMARK=1): its game and start, for the results file and the exit code.
    (string Game, DateTime StartUtc)? benchRun;

    /// <summary>A start straight into play, for one start only (the game side: gpu/shim/bbport_start.cpp): the save
    /// Load made active (BB_START_CONTINUE=1, the title's own Continue) or a checkpoint in practice mode
    /// (BB_START_CHECKPOINT=&lt;task id&gt;). Text names it in the log header.</summary>
    public sealed record StartInto(string Env, string Value, string Text) { public string Text { get; set; } = Text; }

    /// <summary>Starts a game: false when none started (a start already running or claimed, or a check failed; said
    /// in a toast). The claim (`starting`, and the installation's game role across processes) is taken in the same
    /// lock as the checks, so a repeated Play (a double click, a held Enter) never starts a second game. before: runs
    /// once the start is claimed and the checks passed, before the game starts (Load's request for the game; an
    /// IOException from it ends the start, said in a toast). failed: runs when no game started after `before` ran
    /// (that request taken back).</summary>
    bool Play(string? game, bool prepare, bool collection, bool bench = false, StartInto? into = null, bool benchmark = false,
              Action? before = null, Action? failed = null)
    {
        JsonObject s; string start;
        Instances.Lease? lease;
        lock (gate)
        {
            if (run != null || starting) return false;   // (a repeated command: ignored)
            if (updating) { Toast("A version change or update is in progress."); return false; }
            if (collection) game = "u1";   // Uncharted 1's executable with the collection's menu
            if (game != null && Tables.GameKeys.Contains(game)) ls.S["start"] = game;
            start = GameFiles.Str(ls.S, "start");
            if (prepare && Shaders.List(paths, start) == null) { Toast("There is no shader list for this game yet."); return false; }
            var unsupported = GameFiles.UnsupportedVersion(ls.S, start);
            if (prepare && unsupported.Length > 0) { Toast($"Shader preparation is not available for this copy of the game (version {unsupported})."); return false; }
            ls.SaveQuiet();
            var folder = GameFiles.GameFolder(ls.S, start);
            if (folder.Length == 0 || !Directory.Exists(folder)) { Toast("Choose the game folder with eboot.bin.", "error"); Go("game"); return false; }
            if (!GameFiles.Available(ls.S, start)) { Toast("This game is not in the chosen folder.", "error"); return false; }
            // (a game started by another launcher on this installation: a shortcut's --play, the Python launcher)
            lease = Instances.Claim("game", Instances.Installation(paths.PortDir));
            if (lease == null) { Toast("The game is already running (started from a shortcut or another launcher)."); return false; }
            starting = true;
            s = ls.S;
        }
        GameRun? started = null;
        bool closing = false, beforeRan = false;
        string header = "";
        try
        {
            if (before != null) { beforeRan = true; before(); }
            Send(new JsonObject { ["t"] = "logset", ["text"] = "" });
            Dictionary<string, string> env;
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
                if (benchmark && !prepare && !collection)
                {
                    env.Remove("BB_START_CONTINUE"); env.Remove("BB_START_CHECKPOINT");
                    env["BB_BENCHMARK"] = "1";
                    into = null;
                }
                else benchmark = false;
                if (into != null && !prepare && !collection)
                {
                    env.Remove("BB_START_CONTINUE"); env.Remove("BB_START_CHECKPOINT");
                    env[into.Env] = into.Value;
                }
                else into = null;
                closing = ls.On("close_on_play") && !prepare && !bench && !benchmark;
                header = GameEnv.LogHeader(paths, s, version);
                if (into != null) header += "start: " + into.Text + "\n";
                if (benchmark) header += $"start: benchmark (BB_BENCHMARK=1: {Benchmarks.SceneName(start)}, practice mode, 60 s)\n";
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
            // (the game's run.py inherits the game role: it stays held while the game runs, also once a launcher that
            // closes on Play is gone)
            lease.Inheritable(true);
            try { started = GameRun.Start(paths, env, logFile); }
            catch (Exception e)
            {
                AppendLog("Could not start: " + e.Message + "\n");
                runLog?.Dispose(); runLog = null;
            }
            finally { lease.Inheritable(false); }
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { Toast(e.Message, "error"); }
        finally
        {
            if (started == null)
            {
                lease.Dispose();
                if (beforeRan) try { failed?.Invoke(); } catch (Exception e) { Log.Write("taking back a start's request: " + e.Message); }
            }
            lock (gate) { run = started; gameLease = started != null ? lease : null; starting = false; }
        }
        if (started == null) { SendState(); return false; }
        watch = new RunWatch(Tables.GameTitle(start), prepare);
        prepText = prepare ? "Preparing shaders…" : null;
        Status(prepare ? "Preparing shaders…" : "Preparing the game; it opens in its own window…");
        AppendLog(header);
        speed = bench ? new SpeedCheck() : null;
        benchRun = benchmark ? (start, DateTime.UtcNow) : null;
        if (benchmark) Send(new JsonObject { ["t"] = "bench", ["running"] = true, ["scene"] = Benchmarks.SceneName(start) });
        started.OnLine += OnGameLine;
        started.OnExit += code => OnGameExit(code, start);
        started.Begin();
        SavesWhileRunning(true);
        SendState();
        if (closing) _ = Task.Delay(5000).ContinueWith(_ => RequestClose());
        return true;
    }

    /// <summary>A game runs or is being started: by this window, or by another launcher on this installation.</summary>
    bool GameBusy
    {
        get
        {
            lock (gate) if (run != null || starting) return true;
            return Instances.Held("game", Instances.Installation(paths.PortDir));
        }
    }
    bool starting;
    Instances.Lease? gameLease;

    /// <summary>Claimed for a step no game may run beside (Delete, Clear cache): no game runs or is starting, and none
    /// starts until ReleaseIdle. False when one does.</summary>
    bool ClaimIdle()
    {
        lock (gate)
        {
            if (run != null || starting || Instances.Held("game", Instances.Installation(paths.PortDir))) return false;
            starting = true;
            return true;
        }
    }
    void ReleaseIdle() { lock (gate) starting = false; }

    void OnGameLine(string line)
    {
        if (speed?.Line(line) is { } fps) Send(new JsonObject { ["t"] = "bench", ["live"] = true, ["fps"] = fps });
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
        if (speed is { } sc)
        {
            speed = null;
            var r = sc.Result();
            Send(new JsonObject { ["t"] = "bench", ["done"] = true, ["windows"] = r.Windows, ["avg"] = r.Avg, ["low"] = r.Low, ["worst"] = r.Worst });
        }
        var stopping = run?.Stopping ?? false;
        var benchCode = benchRun != null && code is >= 60 and <= 63 ? code : (int?)null;   // (the benchmark's own ends: no crash)
        if (benchRun is { } br)
        {
            benchRun = null;
            BenchFinished(br.Game, br.StartUtc, code, stopping);
        }
        try { runLog?.Dispose(); } catch { }
        runLog = null;
        lock (gate) { run?.Dispose(); run = null; gameLease?.Dispose(); gameLease = null; }
        if (closed) return;
        AppendLog($"\n— the game exited (code {code}) —\n");
        var exit = w.ExitStatus(code, stopping, out var crashed);
        Status(exit?.Text, exit?.Kind ?? "muted");
        if (exit == null) statusText = null;
        if (benchCode is { } bc) { crashed = false; Status(Benchmarks.ExitText(bc), "error"); }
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
        SavesWhileRunning(false);
        SendState();
        if (crashed) Send(new JsonObject { ["t"] = "crashed", ["text"] = statusText });
        if (crashed && !w.Entered && !w.Preparing) OfferRollback();
        if (w.Preparing) NextPreparation(code, stopping);
        // (status lines are one-shot: the next state shows the plain ready line again)
        statusText = null; statusKind = null;
    }

    void AppendLog(string text) => Send(new JsonObject { ["t"] = "log", ["text"] = Privacy.Clean(text), ["max"] = MaxLogLines });

    string BenchUserDir() { lock (gate) { var u = GameFiles.Str(ls.S, "user_dir").Trim(); return u.Length > 0 ? u : paths.UserDir; } }

    /// <summary>The benchmark ended: its results (with the comparison) or what stopped it.</summary>
    void BenchFinished(string game, DateTime startUtc, int code, bool stopped)
    {
        var user = BenchUserDir();
        var made = code == 0 ? Benchmarks.Since(user, Saves.GameNumber(game), startUtc) : null;
        if (made != null) { SendBenchHistory(made); return; }
        var o = new JsonObject { ["t"] = "bench", ["failed"] = true, ["code"] = code, ["game"] = game };
        o["text"] = stopped ? "The benchmark was stopped: nothing was measured."
            : code == 0 ? "The game ended without writing benchmark results."
            : Benchmarks.ExitText(code);
        if (code == 60 && !stopped) o["offer"] = "prepare";          // shaders not prepared: Prepare, then again
        else if (code is 62 or 63 && !stopped) o["offer"] = "quick";  // no scene for this game or version: the quick check
        Send(o);
        SendBenchHistory(null);
    }

    /// <summary>The Help page's results: the run just made (with the previous run of the same scene and settings) and
    /// the last earlier runs.</summary>
    void SendBenchHistory(BenchRun? latest)
    {
        var runs = Benchmarks.Runs(BenchUserDir());
        var o = new JsonObject { ["t"] = "benchHistory", ["history"] = new JsonArray(runs.Take(8).Select(r => (JsonNode)Benchmarks.Summary(r)).ToArray()) };
        if (latest != null)
        {
            o["latest"] = Benchmarks.Summary(latest);
            if (Benchmarks.Previous(runs, latest) is { } prev) o["previous"] = Benchmarks.Summary(prev);
        }
        Send(o);
    }
}
