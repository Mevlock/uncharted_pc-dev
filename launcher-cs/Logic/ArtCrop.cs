// SPDX-License-Identifier: GPL-3.0-or-later
// The cover picture editor's values (the Python launcher's art_crops: zoom 1-3, focus x/y 0-1, as
// uncharted_art.crop_image reads them) and the check that a chosen file is a picture the page can show.
using System.Text.Json.Nodes;

namespace Uncharted.Logic;

public static class ArtCrop
{
    /// <summary>{zoom, x, y} clamped as crop_image clamps them; missing or wrong values are the defaults (1, 0.5, 0.5).</summary>
    public static JsonObject Normal(JsonNode? crop)
    {
        static double Num(JsonNode? n, double def)
        {
            try { return n is JsonValue v && v.TryGetValue<double>(out var d) && double.IsFinite(d) ? d : n is JsonValue s && double.TryParse(s.ToString(), System.Globalization.NumberStyles.Float, Py.Inv, out var p) && double.IsFinite(p) ? p : def; }
            catch (Exception) { return def; }
        }
        var o = crop as JsonObject;
        return new JsonObject
        {
            ["zoom"] = Math.Round(Math.Clamp(Num(o?["zoom"], 1.0), 1.0, 3.0), 4),
            ["x"] = Math.Round(Math.Clamp(Num(o?["x"], 0.5), 0.0, 1.0), 4),
            ["y"] = Math.Round(Math.Clamp(Num(o?["y"], 0.5), 0.0, 1.0), 4),
        };
    }

    /// <summary>"png", "jpeg" or "webp" from the file's first bytes, or null (not a picture, or unreadable).</summary>
    public static string? ImageKind(string path)
    {
        try
        {
            var head = new byte[12];
            using (var f = File.OpenRead(path)) if (f.Read(head, 0, 12) < 12) return null;
            if (head[0] == 0x89 && head[1] == 0x50 && head[2] == 0x4E && head[3] == 0x47) return "png";
            if (head[0] == 0xFF && head[1] == 0xD8 && head[2] == 0xFF) return "jpeg";
            if (head[0] == 'R' && head[1] == 'I' && head[2] == 'F' && head[3] == 'F' && head[8] == 'W' && head[9] == 'E' && head[10] == 'B' && head[11] == 'P') return "webp";
            return null;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return null; }
    }

    public static string Mime(string kind) => kind switch { "png" => "image/png", "webp" => "image/webp", _ => "image/jpeg" };
}
