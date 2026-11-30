// SPDX-License-Identifier: GPL-3.0-or-later
// The controller probe (uncharted_launcher.py detect_controller / parse_controller_probe): bb-probe.exe
// --controller-info or --controller-test N, hidden, 5 s at most.
using System.Diagnostics;

namespace Uncharted.Logic;

public sealed record ControllerInfo(bool Connected, string Name, string Status, bool CanTest);

public static class Controllers
{
    public static string? ProbePath(Paths p) =>
        new[] { p.GetEnv("BB_PROBE"), Path.Combine(p.PortDir, "bin", Paths.Exe("bb-probe")), Path.Combine(p.PortDir, "out", Paths.Exe("bb-probe")) }
            .FirstOrDefault(x => !string.IsNullOrEmpty(x) && File.Exists(x));

    public static ControllerInfo Probe(Paths p, bool test, int strength)
    {
        var probe = ProbePath(p);
        if (probe == null) return new(false, "Not available", $"{Paths.Exe("bb-probe")} was not found.", false);
        try
        {
            var psi = new ProcessStartInfo(probe, test ? $"--controller-test {strength}" : "--controller-info")
            { CreateNoWindow = true, UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true };
            if (OperatingSystem.IsWindows() && !File.Exists(Path.Combine(Path.GetDirectoryName(probe)!, "SDL3.dll")))
            {
                var clang = Path.Combine(p.GetEnv("MSYS2_ROOT") ?? @"C:\msys64", "clang64", "bin");
                if (Directory.Exists(clang)) psi.Environment["PATH"] = clang + Path.PathSeparator + Environment.GetEnvironmentVariable("PATH");
            }
            using var pr = Process.Start(psi)!;
            var outTask = pr.StandardOutput.ReadToEndAsync(); var errTask = pr.StandardError.ReadToEndAsync();
            if (!pr.WaitForExit(5000)) { try { pr.Kill(true); } catch { } throw new TimeoutException("the controller probe did not answer"); }
            if (pr.ExitCode != 0) throw new IOException(errTask.Result.Trim() is { Length: > 0 } e ? e : "controller probe failed");
            return Parse(outTask.Result, test);
        }
        catch (Exception e)
        {
            var msg = e.Message.Length > 120 ? e.Message[..120] : e.Message;
            return new(false, "Not available", "Could not detect the controller: " + msg, false);
        }
    }

    /// <summary>bb-probe's small key=value answer.</summary>
    public static ControllerInfo Parse(string text, bool test)
    {
        var v = text.Split('\n').Where(l => l.Contains('=')).Select(l => l.Split('=', 2))
            .GroupBy(a => a[0].Trim()).ToDictionary(g => g.Key, g => g.Last()[1].Trim());
        bool connected = v.GetValueOrDefault("connected") == "1", rumble = v.GetValueOrDefault("rumble") == "1", tested = v.GetValueOrDefault("tested") == "1";
        if (!connected) return new(false, "No controller detected", "Connect a controller, then detect again.", false);
        var name = v.GetValueOrDefault("name") is { Length: > 0 } n ? n : "Game controller";
        var status = !rumble ? "Connected · Vibration not supported"
            : test ? (tested ? "Connected · Vibration test completed" : "Connected · Vibration test failed")
            : "Connected · Vibration supported";
        return new(true, name, status, rumble);
    }
}
