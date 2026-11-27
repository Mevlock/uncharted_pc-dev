// SPDX-License-Identifier: GPL-3.0-or-later
// The speed check (Help page): the game runs with BB_FPS_LOG=1 and prints "Frame rate: N FPS, slowest frame M ms"
// every 5 seconds. Only the windows after the start of the game code count ("Entering original x86-64 code", the
// status line's marker): the preparation page before it is not the game. The first window after it holds the title
// and the first loading screen and is left out when there are others. (The game's log marks no loading screens.)
// Kept on its own so that the in-game benchmark (BB_BENCHMARK, JSON results) can replace it in one place.
using System.Text.RegularExpressions;

namespace Uncharted.Logic;

public sealed record SpeedResult(int Windows, double? Avg, double? Low, double? Worst);

public sealed class SpeedCheck
{
    static readonly Regex FpsLine = new(@"^Frame rate: ([\d.]+) FPS, slowest frame ([\d.]+) ms");
    readonly List<(double Fps, double Worst)> samples = new();
    bool started;

    /// <summary>Takes one output line; returns the frame rate of a counted window (for the live readout), else null.</summary>
    public string? Line(string line)
    {
        lock (samples)
        {
            if (!started) { started = line.Contains("Entering original x86-64 code"); return null; }
            if (FpsLine.Match(line) is not { Success: true } m) return null;
            samples.Add((double.Parse(m.Groups[1].Value, Py.Inv), double.Parse(m.Groups[2].Value, Py.Inv)));
            return m.Groups[1].Value;
        }
    }

    public SpeedResult Result()
    {
        List<(double Fps, double Worst)> b; lock (samples) b = samples.ToList();
        var use = b.Count > 2 ? b.Skip(1).ToList() : b;
        return use.Count == 0 ? new(0, null, null, null)
            : new(use.Count, Math.Round(use.Average(x => x.Fps), 1), Math.Round(use.Min(x => x.Fps), 1), Math.Round(use.Max(x => x.Worst), 1));
    }
}
