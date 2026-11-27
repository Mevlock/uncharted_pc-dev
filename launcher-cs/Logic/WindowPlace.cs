// SPDX-License-Identifier: GPL-3.0-or-later
using System.Text.Json.Nodes;

namespace Uncharted.Logic;

/// <summary>The launcher window's remembered place (settings.json "window_place"): its top-left corner in physical
/// pixels of the virtual screen, the bounds of the monitor it was on and that monitor's DPI. The window opens there
/// only when it would lie wholly inside the work area of a monitor that is connected now; else centred on the primary
/// monitor. Monitors are matched by their bounds, never by display names (Windows swaps DISPLAYn names).</summary>
public static class WindowPlace
{
    public readonly record struct Rect(int L, int T, int R, int B)
    {
        public int W => R - L; public int H => B - T;
        public bool Contains(Rect o) => o.L >= L && o.T >= T && o.R <= R && o.B <= B;
        public bool Intersects(Rect o) => o.L < R && o.R > L && o.T < B && o.B > T;
    }

    public readonly record struct Monitor(Rect Bounds, Rect Work, int Dpi, bool Primary);

    public sealed record Saved(int X, int Y, Rect MonitorBounds, int Dpi);

    public static Saved? Read(JsonObject s)
    {
        if (s["window_place"] is not JsonObject o) return null;
        try
        {
            var m = o["monitor"]!.AsArray();
            return new Saved((int)o["x"]!, (int)o["y"]!, new Rect((int)m[0]!, (int)m[1]!, (int)m[2]!, (int)m[3]!), (int?)o["dpi"] ?? 96);
        }
        catch { return null; }
    }

    public static JsonObject ToJson(Saved p) => new()
    {
        ["x"] = p.X, ["y"] = p.Y, ["dpi"] = p.Dpi,
        ["monitor"] = new JsonArray(p.MonitorBounds.L, p.MonitorBounds.T, p.MonitorBounds.R, p.MonitorBounds.B),
    };

    /// <summary>The window's size in physical pixels on a monitor of this DPI: the design size (1280 x 800 logical)
    /// scaled, never more than 92 % of the work area (keeping the shape).</summary>
    public static (int W, int H) SizeOn(Monitor m, int width = 1280, int height = 800)
    {
        double k = m.Dpi / 96.0;
        k = Math.Min(k, Math.Min(m.Work.W * .92 / width, m.Work.H * .92 / height));
        return ((int)(width * k), (int)(height * k));
    }

    /// <summary>Where the window opens: (x, y, w, h) physical, and whether the saved place was used.</summary>
    public static (Rect Place, bool Remembered) Choose(Saved? saved, IReadOnlyList<Monitor> monitors, int width = 1280, int height = 800)
    {
        var primary = monitors.FirstOrDefault(m => m.Primary);
        if (monitors.Count == 0) primary = new Monitor(new Rect(0, 0, 1920, 1080), new Rect(0, 0, 1920, 1040), 96, true);
        else if (!primary.Primary) primary = monitors[0];
        if (saved != null)
        {
            // the monitor the saved corner lies on now (by bounds); the window must fit wholly in its work area at its DPI
            foreach (var m in monitors)
            {
                if (!(saved.X >= m.Bounds.L && saved.X < m.Bounds.R && saved.Y >= m.Bounds.T && saved.Y < m.Bounds.B)) continue;
                var (w, h) = SizeOn(m, width, height);
                var r = new Rect(saved.X, saved.Y, saved.X + w, saved.Y + h);
                if (m.Work.Contains(r)) return (r, true);
            }
        }
        var (pw, ph) = SizeOn(primary, width, height);
        int x = primary.Work.L + (primary.Work.W - pw) / 2, y = primary.Work.T + (primary.Work.H - ph) / 2;
        return (new Rect(x, y, x + pw, y + ph), false);
    }
}
