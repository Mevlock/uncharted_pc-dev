// SPDX-License-Identifier: GPL-3.0-or-later
// The desktop shortcut's icon, made on the player's PC from the box art in THEIR OWN game folder (sce_sys/icon0.png,
// the collection's PS4 tile), like the Steam pictures (SteamArt): written only into the player's saves folder, never
// shipped. A Windows .ico with 256, 128, 64, 48, 32 and 16 pixel images, each a 32-bit bitmap (the classic form that
// every Windows reads; the art has no transparency, so the alpha is opaque and the AND mask empty).
namespace Uncharted.Logic;

public static class ShortcutIcon
{
    static readonly int[] Sizes = { 256, 128, 64, 48, 32, 16 };

    /// <summary>The icon from gameDir's box art into iconPath; false (nothing written) when the folder has none.</summary>
    public static bool Write(string gameDir, string iconPath)
    {
        var art = Rgb.ReadPng(Path.Combine(gameDir, "sce_sys", "icon0.png"));
        if (art == null) return false;
        var side = Math.Min(art.W, art.H);
        if (art.W != art.H) art = art.Fill(side, side);
        var tmp = iconPath + ".tmp";
        File.WriteAllBytes(tmp, Ico(Sizes.Select(s => art.Resize(s, s)).ToList()));
        File.Move(tmp, iconPath, true);
        return true;
    }

    /// <summary>An .ico file of these square images (each 1..256 pixels) as 32-bit bitmaps.</summary>
    public static byte[] Ico(IReadOnlyList<Rgb> images)
    {
        var bodies = images.Select(Dib).ToList();
        using var ms = new MemoryStream();
        using var w = new BinaryWriter(ms);
        w.Write((ushort)0); w.Write((ushort)1); w.Write((ushort)images.Count);   // ICONDIR: reserved, type 1 = icon, count
        int offset = 6 + 16 * images.Count;
        for (int i = 0; i < images.Count; i++)
        {
            var img = images[i];
            w.Write((byte)(img.W >= 256 ? 0 : img.W)); w.Write((byte)(img.H >= 256 ? 0 : img.H));   // 0 = 256
            w.Write((byte)0); w.Write((byte)0);                     // no palette, reserved
            w.Write((ushort)1); w.Write((ushort)32);                // planes, bits per pixel
            w.Write(bodies[i].Length); w.Write(offset);
            offset += bodies[i].Length;
        }
        foreach (var b in bodies) w.Write(b);
        return ms.ToArray();
    }

    /// <summary>One icon image: BITMAPINFOHEADER (height doubled: colour + mask), BGRA rows bottom-up, AND mask.</summary>
    static byte[] Dib(Rgb img)
    {
        int w = img.W, h = img.H, maskStride = ((w + 31) / 32) * 4;
        using var ms = new MemoryStream();
        using var o = new BinaryWriter(ms);
        o.Write(40); o.Write(w); o.Write(h * 2); o.Write((ushort)1); o.Write((ushort)32);
        o.Write(0); o.Write(w * h * 4 + maskStride * h); o.Write(0); o.Write(0); o.Write(0); o.Write(0);
        for (int y = h - 1; y >= 0; y--)
            for (int x = 0; x < w; x++)
            {
                int p = (y * w + x) * 3;
                o.Write(img.Px[p + 2]); o.Write(img.Px[p + 1]); o.Write(img.Px[p]); o.Write((byte)255);
            }
        o.Write(new byte[maskStride * h]);   // all 0: every pixel shown
        return ms.ToArray();
    }
}
