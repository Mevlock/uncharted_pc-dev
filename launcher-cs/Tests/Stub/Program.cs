// SPDX-License-Identifier: GPL-3.0-or-later
// A stand-in for the port's Uncharted.exe and for a launcher in a fake package (tests only: it never starts a game).
//   --run              acts as run.py: lines on stdout and stderr in a known order, a PREP line, "Entering original
//                      x86-64 code", a child process (STUB_CHILD=1, to check that Stop ends it), the environment it
//                      got (STUB_ENV=NAME,NAME), BB_FPS_LOG lines, then exits with STUB_EXIT (default 0) after STUB_MS
//   --sleep            sleeps a minute (the child)
//   --install-update T P / anything else: writes its arguments and its folder to stub-calls.txt in its folder
var self = Path.GetDirectoryName(Environment.ProcessPath)!;
void Record(string what) { try { File.AppendAllText(Path.Combine(self, "stub-calls.txt"), what + "\n"); } catch { } }
if (args.Length > 0 && args[0] is "--controller-info" or "--controller-test")
{   // the controller probe's answer: STUB_CONTROLLER ("|" between lines), else no controller
    var file = Environment.GetEnvironmentVariable("STUB_CONTROLLER_FILE");
    var answer = file != null && File.Exists(file) ? File.ReadAllText(file).Trim() : Environment.GetEnvironmentVariable("STUB_CONTROLLER");
    Console.Out.Write((answer ?? "connected=0").Replace('|', '\n') + '\n');
    return 0;
}
if (args.Length > 0 && args[0] == "--sleep") { Record("child " + Environment.ProcessId); Thread.Sleep(60000); return 0; }
if (args.Length > 0 && args[0] == "--run")
{
    Console.Out.WriteLine("run: started"); Console.Out.Flush();
    Console.Error.WriteLine("run: a line on stderr"); Console.Error.Flush();
    Console.Out.WriteLine("PREP 50 1 2 2|1 min left"); Console.Out.Flush();
    foreach (var name in (Environment.GetEnvironmentVariable("STUB_ENV") ?? "").Split(',', StringSplitOptions.RemoveEmptyEntries))
        Console.Out.WriteLine($"env {name}={Environment.GetEnvironmentVariable(name)}");
    if (Environment.GetEnvironmentVariable("STUB_CHILD") == "1")
    {
        var child = System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo(Environment.ProcessPath!, "--sleep") { UseShellExecute = false, CreateNoWindow = true })!;
        Console.Out.WriteLine("child " + child.Id);
    }
    Console.Out.WriteLine("Entering original x86-64 code"); Console.Out.Flush();
    if (Environment.GetEnvironmentVariable("BB_FPS_LOG") == "1")
        foreach (var f in new[] { "30.0", "60.0", "58.5", "61.2" }) Console.Out.WriteLine($"Frame rate: {f} FPS, slowest frame 21.5 ms");
    Console.Error.WriteLine("ERROR: a stand-in problem line"); Console.Error.Flush();
    Console.Out.WriteLine("Shader cache at exit: every file saved"); Console.Out.Flush();
    // BB_BENCHMARK: a fake results file in <BB_USER_DIR>/benchmarks (STUB_BENCH_AVG, the scene from BB_EXE) unless
    // STUB_BENCH_EXIT says the benchmark ended another way (60 shaders not prepared, 61-63)
    if (Environment.GetEnvironmentVariable("BB_BENCHMARK") is { Length: > 0 } bm)
    {
        Console.Out.WriteLine("benchmark " + bm); Console.Out.Flush();
        var bexit = int.TryParse(Environment.GetEnvironmentVariable("STUB_BENCH_EXIT"), out var be) ? be : 0;
        if (bexit != 0) return bexit;
        var game = Environment.GetEnvironmentVariable("BB_EXE") ?? "u3";
        int n = game == "u1" ? 1 : game == "u2" ? 2 : 3;
        var scene = n == 1 ? "u1-jungle" : n == 2 ? "u2-museum" : "u3-market";
        var inv = System.Globalization.CultureInfo.InvariantCulture;
        var avg = double.TryParse(Environment.GetEnvironmentVariable("STUB_BENCH_AVG"), System.Globalization.NumberStyles.Float, inv, out var a) ? a : 196.3;
        var dir = Path.Combine(Environment.GetEnvironmentVariable("BB_USER_DIR") ?? Path.Combine(self, "user"), "benchmarks");
        Directory.CreateDirectory(dir);
        var now = DateTime.Now;
        File.WriteAllText(Path.Combine(dir, $"{now:yyyy-MM-dd_HHmmss}_u{n}.json"),
            "{\"format\":1,\"result\":\"done\",\"time\":\"" + now.ToString("yyyy-MM-ddTHH:mm:ss") + "\",\"scene\":\"" + scene + "\",\"scene_name\":\"Market\",\"checkpoint\":\"market, chapter 2\",\"task_id\":\"14d77ec3\"," +
            "\"game\":{\"number\":" + n + "},\"settings\":{\"render_size\":\"3440x1440\",\"upscaler\":\"DLSS\",\"frame_generation\":\"off\",\"fps_limit\":\"0\",\"hdr\":\"0\"},\"settings_key\":\"stub\"," +
            "\"frames_not_gameplay\":0,\"shader_compiles\":{\"in_play\":0},\"frames\":11778,\"seconds\":60.0,\"avg_fps\":" + avg.ToString(inv) + ",\"low1_fps\":124.8,\"low01_fps\":74.1,\"worst_ms\":19.0,\"frames_over_33ms\":0}");
        return 0;
    }
    Thread.Sleep(int.TryParse(Environment.GetEnvironmentVariable("STUB_MS"), out var ms) ? ms : 0);
    return int.TryParse(Environment.GetEnvironmentVariable("STUB_EXIT"), out var code) ? code : 0;
}
Record("args " + string.Join(" | ", args) + " in " + self + " as " + Path.GetFileName(Environment.ProcessPath));
return 0;
