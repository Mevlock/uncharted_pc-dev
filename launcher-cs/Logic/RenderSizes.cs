// SPDX-License-Identifier: GPL-3.0-or-later
// Port of scripts/port_options.py output_size / render_sizes (the numbers come from options.json "render"). run.py
// still decides what the game gets; the launcher uses this to SHOW the render -> output -> screen chain.
using System.Text.Json.Nodes;

namespace Uncharted.Logic;

public static class RenderSizes
{
    static JsonObject R => Tables.OptionsJson["render"]!.AsObject();
    static double Map(string table, string key) => R[table]![key] is JsonNode n ? (double)n : 0;
    static bool In(string table, string key) => R[table] is JsonObject o ? o.ContainsKey(key) : R[table]!.AsArray().Any(n => (string)n! == key);

    /// <summary>The size the frame is made at: in fullscreen the screen (or the Fullscreen resolution below it), else
    /// the window (port_options.output_size).</summary>
    public static (int W, int H) OutputSize(IReadOnlyDictionary<string, string> values, (int W, int H, int Hz)? display)
    {
        if (values.GetValueOrDefault("fullscreen") == "1" && display is { } m) return FullscreenSize(values.GetValueOrDefault("fullscreen_resolution"), (m.W, m.H));
        var ws = values.GetValueOrDefault("window_size");
        var parts = (string.IsNullOrEmpty(ws) ? "1920x1080" : ws).Split('x');
        return parts.Length == 2 && int.TryParse(parts[0], out var w) && int.TryParse(parts[1], out var h) ? (w, h) : (1920, 1080);
    }

    public static (int W, int H)? ParseSize(string? text)
    {
        var p = (text ?? "").Split('x');
        return p.Length == 2 && int.TryParse(p[0], out var w) && int.TryParse(p[1], out var h) && w > 0 && h > 0 ? (w, h) : null;
    }

    /// <summary>The fullscreen output size: the choice when it fits the desktop (each axis, at least 640 x 360), else
    /// the desktop (port_options.fullscreen_size, the game's bb_fullscreen_size).</summary>
    public static (int W, int H) FullscreenSize(string? choice, (int W, int H) desktop)
    {
        var size = !string.IsNullOrEmpty(choice) && choice != "desktop" ? ParseSize(choice) : null;
        if (size is { } z && 640 <= z.W && z.W <= desktop.W && 360 <= z.H && z.H <= desktop.H) return z;
        return desktop;
    }

    /// <summary>'16:9', '16:10', '21:9' (the 2.33-2.4 ultrawides) or '32:9', else "" (port_options.screen_shape).</summary>
    public static string ScreenShape(int w, int h)
    {
        double r = (double)w / Math.Max(1, h);
        foreach (var (name, lo, hi) in new[] { ("16:10", 1.55, 1.65), ("16:9", 1.7, 1.8), ("21:9", 2.3, 2.45), ("32:9", 3.4, 3.7) })
            if (lo <= r && r <= hi) return name;
        return "";
    }

    /// <summary>The Fullscreen resolution values to offer here: Desktop, then each listed size that fits within the
    /// desktop (both axes; the desktop's own size is Desktop), the desktop's shape first, each group small to large. No
    /// display-mode filter: fullscreen is borderless and the presenter scales the frame (modes: not used). Desktop not
    /// known: every listed size in the list's order. (port_options.fullscreen_resolutions)</summary>
    public static List<string> FullscreenResolutions(List<(int W, int H)> modes, (int W, int H)? desktop)
    {
        var all = Store.ByKey["fullscreen_resolution"].Values.Select(v => v.Value).ToList();
        var sizes = new List<(string V, (int W, int H) Z, int I)>();
        foreach (var (v, i) in all.Skip(1).Select((v, i) => (v, i)))
        {
            var z = ParseSize(v)!.Value;
            if (desktop is { } d && (z.W > d.W || z.H > d.H || z == d)) continue;
            sizes.Add((v, z, i));
        }
        if (desktop is { } dd)
        {
            var shape = ScreenShape(dd.W, dd.H);
            sizes = sizes.OrderBy(x => shape.Length == 0 || ScreenShape(x.Z.W, x.Z.H) != shape)
                         .ThenBy(x => (long)x.Z.W * x.Z.H).ThenBy(x => x.Z.W).ThenBy(x => x.I).ToList();
        }
        return new[] { all[0] }.Concat(sizes.Select(x => x.V)).ToList();
    }

    /// <summary>BB_RENDER_HEIGHT_ALIGN (2, 4, 8, 16, 32), else 4.</summary>
    public static int RenderHeightAlign(string? env) => env is "2" or "4" or "8" or "16" or "32" ? int.Parse(env) : 4;

    /// <summary>(render "WxH", output "WxH") or null for the game's own 1920 x 1080.</summary>
    public static (string Render, string Output)? Compute(string? choice, (int W, int H) output, Func<bool> smallCard, int align = 4)
    {
        choice = string.IsNullOrEmpty(choice) ? "1080" : choice;
        if (choice == "auto")
        {
            if (smallCard()) return null;
            choice = "native";
        }
        double limit = In("4k", choice) || In("4k_upscaled", choice) ? (double)R["pixels_max_big"]! : (double)R["pixels_max"]!;
        double outW = output.W, outH = output.H, width, height;
        if (In("4k", choice)) return (choice, choice);
        if (In("4k_upscaled", choice))
        {
            (outW, outH) = outW / Math.Max(1, outH) > 2.0 ? (3840, 1600) : (3840, 2160);
            var scale = Map("4k_upscaled", choice);
            width = outW / scale; height = outH / scale;
        }
        else if (In("supersampled", choice))
        {
            double sw = outW, sh = outH;
            var factor = Math.Min(1.5, Math.Sqrt((double)R["supersampled_pixels_max"]! / (sw * sh)));
            outW = (int)(sw * factor) / 8 * 8; outH = (int)Math.Round(sh * factor / 2) * 2;
            width = sw * Map("supersampled", choice); height = sh * Map("supersampled", choice);
        }
        else if (In("scales", choice))
        {
            var scale = Map("scales", choice);
            width = outW / scale; height = outH / scale;
        }
        else
        {
            var parts = choice.Split('x');
            if (parts.Length != 2 || !int.TryParse(parts[0], out var fw) || !int.TryParse(parts[1], out var fh)) return null;
            width = fw; height = fh;
        }
        if (width * height > limit)
        {
            var shrink = Math.Sqrt(limit / (width * height));
            width *= shrink; height *= shrink;
        }
        // the game's rule (bbport_sizes.h bb_game_size): the height a multiple of 4, rounded down (Native keeps every
        // common size exactly); a scaled size near 1080 is the game's own 1080. BB_RENDER_HEIGHT_ALIGN=32: the old rule.
        int ih;
        if (align == 32) ih = Math.Abs(height - 1080) < 16 ? 1080 : Math.Max(32, (int)Math.Round(height / 32) * 32);
        else if (choice != "native" && Math.Abs(height - 1080) < 16) ih = 1080;
        else ih = Math.Max(align, (int)height / align * align);
        int iw = (int)width / 16 * 16;
        if (iw < 640 || ih < 360 || (iw == 1920 && ih == 1080 && outW == 1920 && outH == 1080)) return null;
        return ($"{iw}x{ih}", $"{(int)outW}x{(int)outH}");
    }
}
