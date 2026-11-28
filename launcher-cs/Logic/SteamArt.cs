// SPDX-License-Identifier: GPL-3.0-or-later
// Steam library pictures for the launcher's shortcut (port of launcher/uncharted_art.py steam_artwork): made on the
// player's PC from the box art in THEIR OWN game folder (sce_sys/icon0.png, the wide sce_sys/pic1.png), written only
// into Steam's grid folder, never shipped. Cover <id>p.png 600x900 and header <id>.png 920x430: the square box art
// centred on a blurred, darkened copy of itself; hero <id>_hero.png 1920x620: pic1 filling it (else framed too).
// A small RGB image toolkit for that: PNG reading (8-bit, not interlaced), resampling, Gaussian-like blur, blending.
using System.IO.Compression;

namespace Uncharted.Logic;

public sealed class Rgb
{
    public readonly int W, H;
    public readonly byte[] Px;   // RGB, rows top-down
    public Rgb(int w, int h, byte[]? px = null) { W = w; H = h; Px = px ?? new byte[w * h * 3]; }

    /// <summary>A PNG file as RGB (alpha dropped: the box art has none), or null when it cannot be read.</summary>
    public static Rgb? ReadPng(string path)
    {
        try { return DecodePng(File.ReadAllBytes(path)); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or InvalidDataException or IndexOutOfRangeException or ArgumentException) { return null; }
    }

    public static Rgb? DecodePng(byte[] d)
    {
        if (d.Length < 8 || d[0] != 0x89 || d[1] != 0x50 || d[2] != 0x4E || d[3] != 0x47) return null;
        int at = 8, w = 0, h = 0, depth = 0, type = 0, interlace = 0;
        byte[]? palette = null;
        var idat = new MemoryStream();
        static int BE(byte[] b, int i) => (b[i] << 24) | (b[i + 1] << 16) | (b[i + 2] << 8) | b[i + 3];
        while (at + 8 <= d.Length)
        {
            int len = BE(d, at); var kind = System.Text.Encoding.ASCII.GetString(d, at + 4, 4); int data = at + 8;
            if (len < 0 || data + len > d.Length) return null;
            if (kind == "IHDR") { if (len < 13) return null; w = BE(d, data); h = BE(d, data + 4); depth = d[data + 8]; type = d[data + 9]; interlace = d[data + 12]; }
            else if (kind == "PLTE") palette = d[data..(data + len)];
            else if (kind == "IDAT") idat.Write(d, data, len);
            else if (kind == "IEND") break;
            at = data + len + 4;
        }
        int channels = type switch { 0 => 1, 2 => 3, 3 => 1, 4 => 2, 6 => 4, _ => 0 };
        // (the game's pictures are at most 1920 x 1080: 4096 keeps a broken one from taking gigabytes)
        if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || depth != 8 || channels == 0 || interlace != 0 || (type == 3 && palette == null)) return null;
        idat.Position = 0;
        using var z = new ZLibStream(idat, CompressionMode.Decompress);
        int stride = w * channels;
        var raw = new byte[(stride + 1) * h];
        int got = 0, n;
        while (got < raw.Length && (n = z.Read(raw, got, raw.Length - got)) > 0) got += n;
        if (got < raw.Length) return null;
        var cur = new byte[stride]; var prev = new byte[stride];
        var img = new Rgb(w, h);
        for (int y = 0; y < h; y++)
        {
            int f = raw[y * (stride + 1)];
            Array.Copy(raw, y * (stride + 1) + 1, cur, 0, stride);
            for (int i = 0; i < stride; i++)
            {
                int a = i >= channels ? cur[i - channels] : 0, b = prev[i], c = i >= channels ? prev[i - channels] : 0;
                cur[i] = (byte)(cur[i] + f switch
                {
                    0 => 0, 1 => a, 2 => b, 3 => (a + b) / 2,
                    4 => Paeth(a, b, c),
                    _ => throw new InvalidDataException("PNG filter " + f),
                });
            }
            for (int x = 0; x < w; x++)
            {
                int o = (y * w + x) * 3, s = x * channels;
                if (type == 3) { int p = cur[s] * 3; img.Px[o] = palette![p]; img.Px[o + 1] = palette[p + 1]; img.Px[o + 2] = palette[p + 2]; }
                else if (channels <= 2) img.Px[o] = img.Px[o + 1] = img.Px[o + 2] = cur[s];
                else { img.Px[o] = cur[s]; img.Px[o + 1] = cur[s + 1]; img.Px[o + 2] = cur[s + 2]; }
            }
            (cur, prev) = (prev, cur);
        }
        return img;
    }

    static int Paeth(int a, int b, int c)
    {
        int p = a + b - c, pa = Math.Abs(p - a), pb = Math.Abs(p - b), pc = Math.Abs(p - c);
        return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
    }

    public byte[] ToPng() => GameArt.Png(Px, W, H);

    /// <summary>Resampled to w x h (separable triangle filter, widened when shrinking: no aliasing).</summary>
    public Rgb Resize(int w, int h) => ResizeAxis(this, w, true).Let(r => ResizeAxis(r, h, false));

    static Rgb ResizeAxis(Rgb src, int size, bool horizontal)
    {
        int from = horizontal ? src.W : src.H;
        var dst = horizontal ? new Rgb(size, src.H) : new Rgb(src.W, size);
        double scale = (double)size / from, support = Math.Max(1.0, 1.0 / scale);
        int lines = horizontal ? src.H : src.W;
        var acc = new double[3];
        for (int i = 0; i < size; i++)
        {
            double center = (i + 0.5) / scale - 0.5;
            int lo = Math.Max(0, (int)Math.Floor(center - support)), hi = Math.Min(from - 1, (int)Math.Ceiling(center + support));
            var weights = new double[hi - lo + 1]; double total = 0;
            for (int k = lo; k <= hi; k++) total += weights[k - lo] = Math.Max(0, 1 - Math.Abs(k - center) / support);
            if (total <= 0) { weights = new double[] { 1 }; lo = hi = Math.Clamp((int)Math.Round(center), 0, from - 1); total = 1; }
            for (int l = 0; l < lines; l++)
            {
                acc[0] = acc[1] = acc[2] = 0;
                for (int k = lo; k <= hi; k++)
                {
                    double wt = weights[k - lo]; if (wt == 0) continue;
                    int s = horizontal ? (l * src.W + k) * 3 : (k * src.W + l) * 3;
                    acc[0] += src.Px[s] * wt; acc[1] += src.Px[s + 1] * wt; acc[2] += src.Px[s + 2] * wt;
                }
                int o = horizontal ? (l * size + i) * 3 : (i * src.W + l) * 3;
                for (int c = 0; c < 3; c++) dst.Px[o + c] = (byte)Math.Clamp((int)Math.Round(acc[c] / total), 0, 255);
            }
        }
        return dst;
    }

    /// <summary>Scaled to cover w x h, centred, the rest cut off (PIL's _fill).</summary>
    public Rgb Fill(int w, int h)
    {
        double scale = Math.Max((double)w / W, (double)h / H);
        var s = Resize((int)Math.Ceiling(W * scale), (int)Math.Ceiling(H * scale));
        return s.Crop((s.W - w) / 2, (s.H - h) / 2, w, h);
    }

    public Rgb Crop(int x0, int y0, int w, int h)
    {
        var r = new Rgb(w, h);
        for (int y = 0; y < h; y++) Array.Copy(Px, ((y0 + y) * W + x0) * 3, r.Px, y * w * 3, w * 3);
        return r;
    }

    /// <summary>A Gaussian blur of about this radius (three box blurs, as PIL's GaussianBlur(radius) looks).</summary>
    public Rgb Blur(double radius)
    {
        var r = new Rgb(W, H, (byte[])Px.Clone());
        // box sizes for three passes approximating a Gaussian of sigma = radius
        double ideal = Math.Sqrt(12 * radius * radius / 3 + 1);
        int lower = (int)Math.Floor(ideal); if (lower % 2 == 0) lower--;
        int m = (int)Math.Round((12 * radius * radius - 3 * lower * lower - 12 * lower - 9) / (-4.0 * lower - 4));
        for (int pass = 0; pass < 3; pass++)
        {
            int half = ((pass < m ? lower : lower + 2) - 1) / 2;
            BoxAxis(r, half, true); BoxAxis(r, half, false);
        }
        return r;
    }

    static void BoxAxis(Rgb img, int half, bool horizontal)
    {
        if (half < 1) return;
        int len = horizontal ? img.W : img.H, lines = horizontal ? img.H : img.W;
        var line = new int[len * 3];
        for (int l = 0; l < lines; l++)
        {
            for (int i = 0; i < len; i++) { int s = horizontal ? (l * img.W + i) * 3 : (i * img.W + l) * 3; line[i * 3] = img.Px[s]; line[i * 3 + 1] = img.Px[s + 1]; line[i * 3 + 2] = img.Px[s + 2]; }
            for (int c = 0; c < 3; c++)
            {
                // edges repeat the border pixel
                long sum = 0; int width = 2 * half + 1;
                for (int k = -half; k <= half; k++) sum += line[Math.Clamp(k, 0, len - 1) * 3 + c];
                for (int i = 0; i < len; i++)
                {
                    int o = horizontal ? (l * img.W + i) * 3 : (i * img.W + l) * 3;
                    img.Px[o + c] = (byte)((sum + width / 2) / width);
                    sum += line[Math.Min(len - 1, i + half + 1) * 3 + c] - line[Math.Max(0, i - half) * 3 + c];
                }
            }
        }
    }

    /// <summary>Mixed with a plain colour: (1 - t) * this + t * colour (PIL's Image.blend).</summary>
    public Rgb Blend(byte r, byte g, byte b, double t)
    {
        var o = new Rgb(W, H); var col = new[] { r, g, b };
        for (int i = 0; i < Px.Length; i++) o.Px[i] = (byte)Math.Clamp((int)Math.Round(Px[i] * (1 - t) + col[i % 3] * t), 0, 255);
        return o;
    }

    public void Paste(Rgb src, int x0, int y0)
    {
        for (int y = 0; y < src.H; y++)
        {
            int ty = y0 + y; if (ty < 0 || ty >= H) continue;
            for (int x = 0; x < src.W; x++)
            {
                int tx = x0 + x; if (tx < 0 || tx >= W) continue;
                Array.Copy(src.Px, (y * src.W + x) * 3, Px, (ty * W + tx) * 3, 3);
            }
        }
    }
}

static class RgbLet
{
    public static T Let<T>(this Rgb r, Func<Rgb, T> f) => f(r);
}

public static class SteamArt
{
    /// <summary>The square box art centred on a blurred, darkened copy of itself.</summary>
    public static Rgb Framed(Rgb art, int w, int h)
    {
        var bg = art.Fill(w, h).Blur(Math.Max(w, h) / 30.0).Blend(10, 8, 6, 0.35);
        int side = Math.Min(w, h);
        bg.Paste(art.Resize(side, side), (w - side) / 2, (h - side) / 2);
        return bg;
    }

    /// <summary>Cover (p), header and hero for the shortcut with this id, in Steam's grid folder; the files written
    /// (none when the game folder has no box art).</summary>
    public static List<string> Write(string gameDir, string gridDir, uint appId)
    {
        var art = Rgb.ReadPng(Path.Combine(gameDir, "sce_sys", "icon0.png"));
        if (art == null) return new();
        Directory.CreateDirectory(gridDir);
        var wide = Rgb.ReadPng(Path.Combine(gameDir, "sce_sys", "pic1.png"));
        var pictures = new (string Name, Func<Rgb> Make)[]
        {
            ($"{appId}p.png", () => Framed(art, 600, 900)),
            ($"{appId}.png", () => Framed(art, 920, 430)),
            ($"{appId}_hero.png", () => wide != null ? wide.Fill(1920, 620) : Framed(art, 1920, 620)),
        };
        var written = new List<string>();
        foreach (var (name, make) in pictures)
        {
            var file = Path.Combine(gridDir, name);
            File.WriteAllBytes(file, make().ToPng());
            written.Add(file);
        }
        return written;
    }
}
