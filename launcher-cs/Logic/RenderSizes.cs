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

    /// <summary>The size the frame is shown at: the screen in fullscreen, else the window.</summary>
    public static (int W, int H) OutputSize(IReadOnlyDictionary<string, string> values, (int W, int H, int Hz)? display)
    {
        if (values.GetValueOrDefault("fullscreen") == "1" && display is { } m) return (m.W, m.H);
        var ws = values.GetValueOrDefault("window_size");
        var parts = (string.IsNullOrEmpty(ws) ? "1920x1080" : ws).Split('x');
        return parts.Length == 2 && int.TryParse(parts[0], out var w) && int.TryParse(parts[1], out var h) ? (w, h) : (1920, 1080);
    }

    /// <summary>(render "WxH", output "WxH") or null for the game's own 1920 x 1080.</summary>
    public static (string Render, string Output)? Compute(string? choice, (int W, int H) output, Func<bool> smallCard)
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
        int ih = Math.Abs(height - 1080) < 16 ? 1080 : Math.Max(32, (int)Math.Round(height / 32) * 32);
        int iw = (int)width / 16 * 16;
        if (iw < 640 || ih < 360 || (iw == 1920 && ih == 1080 && outW == 1920 && outH == 1080)) return null;
        return ($"{iw}x{ih}", $"{(int)outW}x{(int)outH}");
    }
}
