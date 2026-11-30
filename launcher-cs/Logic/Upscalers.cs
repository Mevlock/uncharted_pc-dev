// SPDX-License-Identifier: GPL-3.0-or-later
// Port of launcher/fsr4_opt.py files / missing / opt_missing and uncharted_launcher.py aa_modes / fsr411_assets /
// xess_available (which anti-aliasing choices this PC can use).
namespace Uncharted.Logic;

public static class Upscalers
{
    static readonly string[] Models = { "native", "quality", "balanced", "performance", "ultraperf", "drs" };
    static readonly string[] Tiers = { "1080", "2160" };

    public static List<string> Fsr4Files()
    {
        var names = new List<string> { "LICENSE-FSR4-v07.txt", "rcas.spv", "spd_auto_exposure.spv" };
        foreach (var model in Models)
        {
            names.Add($"fsr4_model_v07_i8_{model}_initializers.bin"); names.Add($"fsr4_model_v07_i8_{model}_pre_weights.bin");
            names.Add($"fsr4_model_v07_i8_{model}_shader_manifest.json");
            foreach (var tier in Tiers)
            {
                names.Add($"fsr4_model_v07_i8_{model}_{tier}_pre.spv"); names.Add($"fsr4_model_v07_i8_{model}_{tier}_post.spv");
                for (int n = 1; n <= 12; n++) names.Add($"fsr4_model_v07_i8_{model}_{tier}_pass{n}.spv");
            }
        }
        return names;
    }

    static bool Present(string path) { try { var f = new FileInfo(path); return f.Exists && f.Length > 0; } catch { return false; } }

    public static List<string> Fsr4Missing(string folder) => Fsr4Files().Where(n => !Present(Path.Combine(folder, n))).ToList();

    public static List<string> Fsr4OptMissing(string folder)
    {
        var list = new List<string>();
        foreach (var model in Models)
            foreach (var tier in Tiers)
                foreach (var name in new[] { $"fsr4_model_v07_i8_{model}_{tier}_post.spv", $"fsr4_model_v07_i8_{model}_{tier}_pass11.spv" })
                    if (!Present(Path.Combine(folder, "opt", name))) list.Add(name);
        return list;
    }

    /// <summary>The FSR 4 files' state, as the Display page's line says it.</summary>
    public static string Fsr4Status(Paths p)
    {
        var files = Fsr4Missing(p.Fsr4Dir); var opt = Fsr4OptMissing(p.Fsr4Dir);
        if (files.Count == 0 && opt.Count == 0) return "Installed";
        if (files.Count == 0) return "Downloaded; the faster passes are not built yet";
        if (files.Count == Fsr4Files().Count) return "Not installed";
        return $"{files.Count} of {Fsr4Files().Count} files missing";
    }

    /// <summary>The folder with spirv-cross.exe and glslangValidator.exe (the package's bin; in a source tree also
    /// MSYS2's), or null. A package never runs them from anywhere else: C:\msys64 can be made by any account of the PC.</summary>
    public static string? Fsr4Tools(Paths p)
    {
        if (!OperatingSystem.IsWindows())
        {
            // Linux: the package's bin (packaging/linux/package.sh bundles them); outside a frozen package also the
            // system's own (root-owned /usr/bin, /usr/local/bin: spirv-cross and glslang packages), never other PATH
            // folders, which the user's account can write (as Windows never takes C:\msys64 in a package).
            var linux = new List<string> { Path.Combine(p.PortDir, "bin") };
            if (!p.Frozen) linux.AddRange(new[] { "/usr/bin", "/usr/local/bin" });
            foreach (var f in linux)
                if (File.Exists(Path.Combine(f, "spirv-cross")) && File.Exists(Path.Combine(f, "glslangValidator"))) return f;
            return null;
        }
        var folders = p.Frozen ? new[] { Path.Combine(p.PortDir, "bin") } : new[] { Path.Combine(p.PortDir, "bin"), @"C:\msys64\clang64\bin" };
        foreach (var f in folders)
            if (File.Exists(Path.Combine(f, "spirv-cross.exe")) && File.Exists(Path.Combine(f, "glslangValidator.exe"))) return f;
        return null;
    }

    /// <summary>The FSR 4 download and build: launcher/fsr4_opt.py --launcher (the one implementation, shared with the
    /// Python launcher; its work folder sits inside fsr4_shaders, so nothing is renamed across drives), run through the
    /// package's Uncharted.exe --script (or python in a source tree). progress(text) per line; returns null when done,
    /// else why not. scriptOverride / toolsOverride: tests.</summary>
    public static string? Fsr4Download(Paths p, Action<string> progress, string? toolsOverride = null)
    {
        var tools = toolsOverride ?? Fsr4Tools(p);
        if (tools == null) return OperatingSystem.IsWindows() ? "spirv-cross.exe and glslangValidator.exe are missing from the bin folder"
                                                              : "spirv-cross and glslangValidator are missing (bin folder or system)";
        string file, args;
        var script = Path.Combine(p.PortDir, "scripts", "fsr4_opt.py");
        if (!File.Exists(script)) script = Path.Combine(p.PortDir, "launcher", "fsr4_opt.py");
        var tail = $"--launcher {WinProcess.Quote(p.Fsr4Dir)} {WinProcess.Quote(tools)}";
        if (p.Frozen) { file = p.FrozenLauncher; args = $"--script {WinProcess.Quote(script)} {tail}"; }
        else { file = p.Python; args = $"{WinProcess.Quote(script)} {tail}"; }
        var env = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        foreach (System.Collections.DictionaryEntry e in Environment.GetEnvironmentVariables()) env[(string)e.Key] = (string?)e.Value ?? "";
        env["PYTHONUNBUFFERED"] = "1"; env["PYTHONUTF8"] = "1";
        using var proc = WinProcess.Start(file, args, p.PortDir, env, null);
        string? failure = null; bool done = false;
        using (var r = new StreamReader(proc.Output!))
        {
            string? line;
            while ((line = r.ReadLine()) != null)
            {
                var w = line.Split(' ');
                if (line.StartsWith("FSR4 download ") && w.Length == 4) progress($"Downloading… {w[2]} of {w[3]}");
                else if (line.StartsWith("FSR4 build ") && w.Length == 4) progress($"Building the faster passes… {w[2]} of {w[3]}");
                else if (line == "FSR4 done") done = true;
                else if (line.StartsWith("FSR4 failed: ")) failure = line["FSR4 failed: ".Length..];
            }
        }
        var code = proc.WaitForExit();
        return done && code == 0 ? null : failure ?? $"the FSR 4 script stopped (code {code})";
    }

    public static bool Fsr411Assets(Paths p) =>
        !string.IsNullOrEmpty(p.GetEnv("BB_FSR411_DIR")) ||
        Directory.Exists(Path.Combine(p.PortDir, "fsr4_411")) || Directory.Exists(Path.Combine(p.DataDir, "fsr4_411"));

    public static bool XessAvailable(Paths p)
    {
        if (p.GetEnv("BB_XESS_DLL") is { Length: > 0 } o) return File.Exists(o);
        return new[] { "bin", "out" }.Any(f => File.Exists(Path.Combine(p.PortDir, f, "libxess.dll")));
    }

    /// <summary>The anti-aliasing values this PC can choose (aa_modes): FSR 4 once its files are there, FSR 4.1.1 with
    /// its assets, XeSS with libxess.dll.</summary>
    public static List<string> AvailableModes(Paths p)
    {
        var modes = Tables.Rows("anti_aliasing").Select(r => r[0]).Where(m => m != "fsr4" || Fsr4Missing(p.Fsr4Dir).Count == 0).ToList();
        if (Fsr411Assets(p)) modes.Add(Tables.Strings("fsr411")[0]);
        if (XessAvailable(p)) modes.Add(Tables.Strings("xess")[0]);
        return modes;
    }
}
