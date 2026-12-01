// SPDX-License-Identifier: GPL-3.0-or-later
// The covers from the PLAYER'S OWN game files (never shipped): the collection front end's per-game Drake art in
// u1data/build/main/pak19/ps4/menu.pak, read at run time and cached. The .pak layout (header, page table, texture
// descriptors before the full source path: data offset -0x38, size -0x30, DXGI format -0x24, mips/width/height -0x1c;
// a texture's data after the pak's last page) follows the reading of alphaZomega's fmt_nd_pak (Noesis plugin); no code
// is taken from it. PS4 textures: 8x8-block tiles in rows, Morton order inside a tile, picture rows bottom-up;
// BC1 colour, BC4 masks. The cover: the Drake picture over the front end's own paper, through the game's own Drake
// mask (which leaves the logo text out).
using System.IO.Compression;
using System.Text;
using System.Text.RegularExpressions;

namespace Uncharted.Logic;

public static class GameArt
{
    /// <summary>Bump when the decoding or the composition changes: cached covers are made again.</summary>
    public const int Version = 1;
    public const int CoverSize = 512;

    public static string? MenuPak(string gameDir)
    {
        var p = Path.Combine(gameDir, "u1data", "build", "main", "pak19", "ps4", "menu.pak");
        return File.Exists(p) ? p : null;
    }

    public sealed record Texture(string Name, int Format, int Width, int Height, byte[] Data);

    /// <summary>The named textures (file names, e.g. "u1-drake-color.tga") from a pak: only the header, the pages and
    /// each texture's top mip are read.</summary>
    public static Dictionary<string, Texture> Read(string pakPath, IEnumerable<string> names)
    {
        var want = names.ToHashSet(StringComparer.OrdinalIgnoreCase);
        var found = new Dictionary<string, Texture>(StringComparer.OrdinalIgnoreCase);
        using var f = File.OpenRead(pakPath);
        var head = new byte[32]; f.ReadExactly(head);
        uint magic = BitConverter.ToUInt32(head, 0), pageCount = BitConverter.ToUInt32(head, 16), pageTab = BitConverter.ToUInt32(head, 20);
        if (magic is not (2681 or 68217 or 2147486329)) throw new InvalidDataException("not a Naughty Dog pak");
        // (a page table that does not fit in the file is a broken pak, never a huge allocation)
        if (pageCount == 0 || pageTab > f.Length || pageCount > (f.Length - pageTab) / 12) throw new InvalidDataException("unexpected pak layout");
        var tab = new byte[12L * pageCount]; f.Seek(pageTab, SeekOrigin.Begin); f.ReadExactly(tab);
        long baseOff = BitConverter.ToUInt32(tab, (int)(12 * (pageCount - 1))) + BitConverter.ToUInt32(tab, (int)(12 * (pageCount - 1)) + 4);
        if (baseOff <= 0 || baseOff > 64 << 20) throw new InvalidDataException("unexpected pak layout");
        var d = new byte[baseOff]; f.Seek(0, SeekOrigin.Begin); f.ReadExactly(d);
        var text = Encoding.Latin1.GetString(d);
        // (the drive letter in either case: the collection's menu.pak has "d:/dev/...", the games sold on their own
        // "D:/dev/..." (EU Uncharted 1 CUSA03280), and a case-sensitive match found nothing there)
        foreach (Match m in Regex.Matches(text, @"[a-z]:/dev/[^\x00]*?/build/texture2/[^\x00]*?\.tga", RegexOptions.IgnoreCase))
        {
            var name = m.Value[(m.Value.LastIndexOf('/') + 1)..];
            int st = m.Index;
            if (!want.Contains(name) || found.ContainsKey(name) || st < 0x38) continue;
            uint off = BitConverter.ToUInt32(d, st - 0x38), size = BitConverter.ToUInt32(d, st - 0x30), fmt = BitConverter.ToUInt32(d, st - 0x24);
            int w = BitConverter.ToInt32(d, st - 0x18), h = BitConverter.ToInt32(d, st - 0x14);
            if (fmt is not (0x47 or 0x48 or 0x50) || w is <= 0 or > 4096 || h is <= 0 or > 4096 || baseOff + off + size > f.Length) continue;
            int top = Math.Max(1, (w + 3) / 4) * Math.Max(1, (h + 3) / 4) * 8;
            if (top > size) continue;
            var data = new byte[top]; f.Seek(baseOff + off, SeekOrigin.Begin); f.ReadExactly(data);
            found[name] = new Texture(name, (int)fmt, w, h, data);
        }
        return found;
    }

    static (int X, int Y) Morton(int i)
    {
        int x = 0, y = 0;
        for (int b = 0; b < 3; b++) { x |= ((i >> (2 * b)) & 1) << b; y |= ((i >> (2 * b + 1)) & 1) << b; }
        return (x, y);
    }

    /// <summary>Top mip to pixels: RGBA for BC1, one channel (in R, G, B and A) for BC4.</summary>
    public static byte[] Decode(Texture t)
    {
        int w = t.Width, h = t.Height, bw = Math.Max(1, w / 4), bh = Math.Max(1, h / 4), tilesX = Math.Max(1, bw / 8);
        var px = new byte[w * h * 4];
        var block = new byte[16 * 4];
        for (int i = 0; i < bw * bh; i++)
        {
            int tile = i / 64, within = i % 64;
            var (mx, my) = Morton(within);
            int bx = (tile % tilesX) * 8 + mx, by = (tile / tilesX) * 8 + my;
            if (bx >= bw || by >= bh) continue;
            if (t.Format == 0x50) Bc4(t.Data, i * 8, block); else Bc1(t.Data, i * 8, block);
            for (int k = 0; k < 16; k++)
            {
                int x = bx * 4 + k % 4, y = h - 1 - (by * 4 + k / 4);   // rows bottom-up
                if (x >= w || y < 0) continue;
                Buffer.BlockCopy(block, k * 4, px, (y * w + x) * 4, 4);
            }
        }
        return px;
    }

    static void Bc1(byte[] d, int at, byte[] o)
    {
        ushort c0 = BitConverter.ToUInt16(d, at), c1 = BitConverter.ToUInt16(d, at + 2); uint bits = BitConverter.ToUInt32(d, at + 4);
        var p = new int[16];
        void Col(int idx, ushort c) { p[idx * 4] = (c >> 11) * 255 / 31; p[idx * 4 + 1] = ((c >> 5) & 63) * 255 / 63; p[idx * 4 + 2] = (c & 31) * 255 / 31; p[idx * 4 + 3] = 255; }
        Col(0, c0); Col(1, c1);
        for (int ch = 0; ch < 3; ch++)
        {
            if (c0 > c1) { p[8 + ch] = (2 * p[ch] + p[4 + ch]) / 3; p[12 + ch] = (p[ch] + 2 * p[4 + ch]) / 3; }
            else { p[8 + ch] = (p[ch] + p[4 + ch]) / 2; p[12 + ch] = 0; }
        }
        p[11] = 255; p[15] = c0 > c1 ? 255 : 0;
        for (int k = 0; k < 16; k++) { int s = (int)((bits >> (2 * k)) & 3); for (int ch = 0; ch < 4; ch++) o[k * 4 + ch] = (byte)p[s * 4 + ch]; }
    }

    static void Bc4(byte[] d, int at, byte[] o)
    {
        int a0 = d[at], a1 = d[at + 1];
        ulong bits = 0; for (int i = 0; i < 6; i++) bits |= (ulong)d[at + 2 + i] << (8 * i);
        Span<int> pal = stackalloc int[8];
        pal[0] = a0; pal[1] = a1;
        if (a0 > a1) for (int i = 1; i < 7; i++) pal[i + 1] = ((7 - i) * a0 + i * a1) / 7;
        else { for (int i = 1; i < 5; i++) pal[i + 1] = ((5 - i) * a0 + i * a1) / 5; pal[6] = 0; pal[7] = 255; }
        for (int k = 0; k < 16; k++) { var v = (byte)pal[(int)((bits >> (3 * k)) & 7)]; o[k * 4] = o[k * 4 + 1] = o[k * 4 + 2] = o[k * 4 + 3] = v; }
    }

    /// <summary>The first of these folders with the collection front end's menu.pak (the collection's own folder, or a
    /// game sold on its own that carries it: EU Uncharted 1 does, Uncharted 2 and 3 on their own do not), else null.</summary>
    public static string? MenuPakFolder(IEnumerable<string> folders) =>
        folders.FirstOrDefault(f => f.Length > 0 && MenuPak(f) != null);

    /// <summary>Covers for games sold on their own when no folder has the menu.pak: each game's own box art (its
    /// sce_sys/icon0.png, the PS4 tile, 512x512), made once per icon (its size and time and this Version are the key).
    /// Only the games given (folder per game key); a game whose icon cannot be read is left out.</summary>
    public static Dictionary<string, string> CoversFromIcons(IReadOnlyDictionary<string, string> folders, string cacheDir)
    {
        var made = new Dictionary<string, string>();
        foreach (var (g, folder) in folders)
        {
            var icon = Path.Combine(folder, "sce_sys", "icon0.png");
            if (!File.Exists(icon)) continue;
            var fi = new FileInfo(icon);
            var key = $"{Version}|{fi.Length}|{fi.LastWriteTimeUtc.Ticks}";
            var file = Path.Combine(cacheDir, $"cover_{g}_icon.png");
            var stamp = file + ".key";
            try { if (File.Exists(file) && File.ReadAllText(stamp) == key) { made[g] = file; continue; } } catch { }
            var art = Rgb.ReadPng(icon);
            if (art == null) continue;
            if (art.W != CoverSize || art.H != CoverSize) art = art.Fill(CoverSize, CoverSize);
            Directory.CreateDirectory(cacheDir);
            Store.WriteAtomic(file, art.ToPng());
            Store.WriteAtomic(stamp, key);
            made[g] = file;
        }
        return made;
    }

    /// <summary>The three covers (u1, u2, u3) as PNG files in cacheDir, made once per menu.pak (its size and time and
    /// this decoder's Version are the key). Returns the files, or null when the pak cannot be read.</summary>
    public static Dictionary<string, string>? Covers(string gameDir, string cacheDir)
    {
        var pak = MenuPak(gameDir);
        if (pak == null) return null;
        var fi = new FileInfo(pak);
        var key = $"{Version}|{fi.Length}|{fi.LastWriteTimeUtc.Ticks}";
        var stampFile = Path.Combine(cacheDir, "covers.key");
        var files = Tables.GameKeys.ToDictionary(g => g, g => Path.Combine(cacheDir, $"cover_{g}.png"));
        try { if (File.ReadAllText(stampFile) == key && files.Values.All(File.Exists)) return files; } catch { }
        var names = new List<string> { "screen-background-color.tga" };
        foreach (var g in Tables.GameKeys) { names.Add($"{g}-drake-color.tga"); names.Add($"{g}-drake-trans.tga"); }
        var tex = Read(pak, names);
        if (!names.All(tex.ContainsKey)) return null;
        var paper = tex["screen-background-color.tga"]; var paperPx = Decode(paper);
        Directory.CreateDirectory(cacheDir);
        foreach (var g in Tables.GameKeys)
        {
            var color = tex[$"{g}-drake-color.tga"]; var mask = tex[$"{g}-drake-trans.tga"];
            var c = Decode(color); var m = Decode(mask);
            int n = CoverSize, sx = color.Width / n, sy = color.Height / n;
            var rgb = new byte[n * n * 3];
            for (int y = 0; y < n; y++)
                for (int x = 0; x < n; x++)
                {
                    // the paper: its middle square, scaled to the cover
                    int px0 = paper.Width / 2 - paper.Height / 2 + x * paper.Height / n, py0 = y * paper.Height / n;
                    int pi = (py0 * paper.Width + px0) * 4;
                    // the Drake picture and its mask, box-filtered down
                    double r = 0, gg = 0, b = 0, a = 0; int cnt = 0;
                    for (int yy = 0; yy < sy; yy++)
                        for (int xx = 0; xx < sx; xx++)
                        {
                            int ci = (((y * sy + yy) * color.Width) + x * sx + xx) * 4;
                            int mi = (((y * sy + yy) * mask.Width) + (x * sx + xx) * mask.Width / color.Width) * 4;
                            r += c[ci]; gg += c[ci + 1]; b += c[ci + 2]; a += m[Math.Min(mi, m.Length - 4)]; cnt++;
                        }
                    r /= cnt; gg /= cnt; b /= cnt; a = a / cnt / 255.0;
                    int o = (y * n + x) * 3;
                    rgb[o] = (byte)(paperPx[pi] * (1 - a) + r * a);
                    rgb[o + 1] = (byte)(paperPx[pi + 1] * (1 - a) + gg * a);
                    rgb[o + 2] = (byte)(paperPx[pi + 2] * (1 - a) + b * a);
                }
            // (on the disk before the key that says they are current: after a power cut a key never stands for a
            // zeroed picture)
            Store.WriteAtomic(files[g], Png(rgb, n, n));
        }
        Store.WriteAtomic(stampFile, key);
        return files;
    }

    /// <summary>A plain RGB PNG (filter 0 rows, zlib).</summary>
    public static byte[] Png(byte[] rgb, int w, int h)
    {
        var o = new MemoryStream();
        o.Write(new byte[] { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A });
        void Chunk(string type, byte[] data)
        {
            var len = BitConverter.GetBytes(data.Length); Array.Reverse(len); o.Write(len);
            var td = Encoding.ASCII.GetBytes(type).Concat(data).ToArray(); o.Write(td);
            var crc = BitConverter.GetBytes(Crc(td)); Array.Reverse(crc); o.Write(crc);
        }
        var ihdr = new byte[13];
        void BE(int at, int v) { ihdr[at] = (byte)(v >> 24); ihdr[at + 1] = (byte)(v >> 16); ihdr[at + 2] = (byte)(v >> 8); ihdr[at + 3] = (byte)v; }
        BE(0, w); BE(4, h); ihdr[8] = 8; ihdr[9] = 2;
        Chunk("IHDR", ihdr);
        var raw = new MemoryStream();
        using (var z = new ZLibStream(raw, CompressionLevel.Optimal, true))
            for (int y = 0; y < h; y++) { z.WriteByte(0); z.Write(rgb, y * w * 3, w * 3); }
        Chunk("IDAT", raw.ToArray());
        Chunk("IEND", Array.Empty<byte>());
        return o.ToArray();
    }

    static uint Crc(byte[] data)
    {
        uint c = 0xFFFFFFFF;
        foreach (var b in data) { c ^= b; for (int k = 0; k < 8; k++) c = (c & 1) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1; }
        return c ^ 0xFFFFFFFF;
    }
}
