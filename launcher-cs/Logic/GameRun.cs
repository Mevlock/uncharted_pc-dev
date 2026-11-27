// SPDX-License-Identifier: GPL-3.0-or-later
// Port of uncharted_launcher.py play / read_output / drain_once / show_preparation / GameJob / play_without_window.
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;

namespace Uncharted.Logic;

/// <summary>A started game: run.py (through the packaged Uncharted.exe --run, or python in a source tree) and
/// everything it starts, in one Windows job so Stop ends them all. Its output lines come through OnLine (on the reader
/// thread), then OnExit with the exit code. The reader is a foreground thread: a launcher whose window closed keeps
/// reading until the game exits (the scripts' next print would fail on a pipe nobody reads).</summary>
public sealed class GameRun : IDisposable
{
    readonly WinProcess proc;
    public event Action<string>? OnLine;
    public event Action<int>? OnExit;
    public bool Stopping { get; private set; }
    public int Pid => proc.Pid;

    GameRun(WinProcess proc) { this.proc = proc; }

    /// <summary>The command that runs run.py: (file, arguments).</summary>
    public static (string File, string Args) Command(Paths p)
    {
        if (p.Frozen) return (p.FrozenLauncher, "--run");
        var python = p.GetEnv("UNCHARTED_PYTHON") is { Length: > 0 } py ? py : "python";
        return (python, WinProcess.Quote(Path.Combine(p.PortDir, "run.py")));
    }

    /// <summary>Starts the game. logFile: the output goes straight into this file (close-on-play) and no lines are read.
    /// Call Begin() once the events are attached.</summary>
    public static GameRun Start(Paths p, IDictionary<string, string> env, string? logFile = null)
    {
        var (file, args) = Command(p);
        return new GameRun(WinProcess.Start(file, args, p.PortDir, env, logFile));
    }

    public void Begin()
    {
        var t = new Thread(() =>
        {
            if (proc.Output != null)
            {
                try
                {
                    // (bytes decoded per line as Python did: raw.decode('utf-8', errors='replace'))
                    var buf = new MemoryStream(); var one = new byte[4096]; int n;
                    while ((n = proc.Output.Read(one, 0, one.Length)) > 0)
                    {
                        int start = 0;
                        for (int i = 0; i < n; i++)
                            if (one[i] == (byte)'\n')
                            {
                                buf.Write(one, start, i + 1 - start); start = i + 1;
                                OnLine?.Invoke(Encoding.UTF8.GetString(buf.GetBuffer(), 0, (int)buf.Length));
                                buf.SetLength(0);
                            }
                        buf.Write(one, start, n - start);
                    }
                    if (buf.Length > 0) OnLine?.Invoke(Encoding.UTF8.GetString(buf.GetBuffer(), 0, (int)buf.Length));
                }
                catch (IOException) { }
            }
            var code = proc.WaitForExit();
            OnExit?.Invoke(code);
        }) { IsBackground = false, Name = "game output" };
        t.Start();
    }

    public void Stop() { Stopping = true; proc.Terminate(); }

    public void Dispose() => proc.Dispose();
}

/// <summary>What the game's output says, line by line (drain_once): running, problems, the preparation's progress and
/// the shader files saved at the exit. The page shows Status/PrepText; no window toolkit in here.</summary>
public sealed class RunWatch
{
    public bool Entered, Preparing, PrepShown, PrepBehind;
    public int ExitLeft;
    public string LastProblem = "";
    public string GameTitle;
    public int PrepPercent = -1;

    public RunWatch(string gameTitle, bool preparing) { GameTitle = gameTitle; Preparing = preparing; }

    public string? Status, PrepText;    // set by Line(): null = unchanged
    public bool StatusGold = true;

    /// <summary>Takes one output line; returns false for a PREP line (the bar's, not for the log).</summary>
    public bool Line(string item)
    {
        Status = PrepText = null;
        if (item.StartsWith("PREP ")) { Preparation(item); PrepShown = true; return false; }
        var stripped = item.Trim();
        if (stripped.StartsWith("STOP:") || stripped.StartsWith("ERROR") || stripped.StartsWith("GPU crash: the") || stripped.StartsWith("Fault:") ||
            (stripped.Contains("failed") && !stripped.StartsWith("GPU [")) ||
            stripped.StartsWith("No eboot.bin") || stripped.StartsWith("No big") || stripped.StartsWith("Set BB_GAME_DIR") || stripped.StartsWith("bb-probe.exe not found"))
        {
            if (LastProblem.Length == 0 || stripped.StartsWith("STOP:") || stripped.StartsWith("GPU crash")) LastProblem = stripped;
        }
        if (item.Contains("Entering original x86-64 code"))
        {
            Entered = true;
            Status = "The game is running.";
            if (PrepShown && !Preparing)
            {
                PrepShown = false;
                PrepText = PrepBehind ? $"{GameTitle}: prepared; the shaders are still being saved while you play." : $"{GameTitle}: shaders prepared.";
            }
        }
        else if (item.StartsWith("Preparation: ") && item.Contains("behind the game") && item.Contains("saved under")) PrepBehind = true;
        else if (item.StartsWith("Preparation: every shader file saved"))
        {
            if (PrepBehind) { PrepBehind = false; PrepText = $"{GameTitle}: shaders prepared."; }
        }
        else if (item.StartsWith("Preparation: ") && item.Contains("shader files could not be saved: no prepared marker"))
        {
            var w = Py.Split(item);
            ExitLeft = w.Length > 1 && int.TryParse(w[1], out var n) ? Math.Max(1, n) : 1;
        }
        else if (item.StartsWith("Shader cache at exit: "))
        {
            var words = Py.Split(item);
            if (words.Contains("saving") || words[^1] == "left")
            {
                var left = words.FirstOrDefault(w => w.All(char.IsAsciiDigit)) ?? "";
                Status = $"Saving the prepared shaders before the game ends: {left} left";
            }
            else if (item.Contains("left after"))
            {
                var i = item.IndexOf("writes pending, ", StringComparison.Ordinal);
                ExitLeft = i >= 0 && int.TryParse(Py.Split(item[(i + 16)..]).FirstOrDefault(), out var n) ? n : 0;
            }
        }
        else if (item.StartsWith("Switching to "))
        {
            ExitLeft = 0; PrepBehind = false;
            Status = "Starting the next game of the collection…";
        }
        return true;
    }

    /// <summary>'PREP &lt;percent&gt; &lt;done&gt; &lt;total&gt; &lt;step&gt; [&lt;steps&gt;]|&lt;time left&gt;'.</summary>
    void Preparation(string line)
    {
        var bar = line.TrimEnd('\r', '\n').Split('|', 2);
        var fields = Py.Split(bar[0]).Skip(1).ToArray();
        var left = bar.Length > 1 ? bar[1].Trim() : "";
        if (fields.Length < 4 || !int.TryParse(fields[0], out var percent) || !int.TryParse(fields[1], out var done) ||
            !int.TryParse(fields[2], out var total) || !int.TryParse(fields[3], out var step)) return;
        bool three = fields.Length > 4 && int.TryParse(fields[4], out var st) && st == 3;
        string StepText(int s) => three ? s switch
        {
            0 => "Starting…", 1 => "Step 1 of 3: reading the shaders", 2 => "Step 2 of 3: compiling them for your graphics card",
            3 => "Finishing…", 4 => "Step 3 of 3: saving the prepared shaders",
            5 => "Step 1 of 3: finding the shaders in your game files (only this once)", 6 => "Moving the shader cache into one file (only this once)", _ => "",
        } : s switch
        {
            0 => "Starting…", 1 => "Step 1 of 2: reading the shaders", 2 => "Step 2 of 2: compiling them for your graphics card",
            3 => "Finishing…", 4 => "Saving the prepared shaders",
            5 => "Step 1 of 2: finding the shaders in your game files (only this once)", 6 => "Moving the shader cache into one file (only this once)", _ => "",
        };
        PrepPercent = percent;
        var text = $"{StepText(step)}   {percent} %";
        if (step == 5 && total != 0) text += $"   ({Py.Fixed(done / 1024.0, 1)} / {Py.Fixed(total / 1024.0, 1)} GB)";
        else if (step is 1 or 2 or 4 or 6 && total != 0) text += $"   ({done} / {total})";
        if (left.Length > 0) text += " · " + left;
        PrepText = text;
        Status = $"Preparing shaders: {percent} %" + (left.Length > 0 ? " · " + left : "");
    }

    /// <summary>The status after the exit (drain_once's tuple branch); null = the plain ready line.</summary>
    public (string Text, string Kind)? ExitStatus(int code, bool stopping, out bool crashed)
    {
        crashed = false;
        if (!stopping && code != 0) { crashed = true; return ("The game stopped: " + Cut(LastProblem.Length > 0 ? LastProblem : "see the Log page", 110), "error"); }
        if (ExitLeft != 0) return ($"{ExitLeft} shader files were not saved; they are built again when needed.", "muted");
        if (Preparing && code == 0 && !stopping) return ("Shaders prepared.", "gold");
        if (Preparing && stopping) return ("Preparation stopped; it continues next time.", "muted");
        if (!stopping && !Entered) { crashed = true; return ("The game stopped: " + Cut(LastProblem.Length > 0 ? LastProblem : "see the Log page", 110), "error"); }
        return null;
    }

    static string Cut(string s, int n) => s.Length > n ? s[..n] : s;
}
