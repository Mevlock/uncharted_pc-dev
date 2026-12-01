// SPDX-License-Identifier: GPL-3.0-or-later
// The launcher's music from the PLAYER'S OWN game files (never shipped): the collection front end's menu theme,
// u1data/build/main/sound1/music/837_UCCMenuEdit.xvag. XVAG (little-endian here): "XVAG", header size at 4; chunks
// "fmat" (channels, codec 9 = ATRAC9, sample count, rate) and "a9in" (superframe bytes, samples per superframe, the
// 4-byte ATRAC9 config); the ATRAC9 superframes follow the header. Decoded with LibAtrac9 (MIT, ThirdParty), the 4
// channels (quad) mixed to stereo, cached as a WAV with a loop (smpl chunk) in the launcher's data folder.
using System.Text;

namespace Uncharted.Logic;

public static class GameMusic
{
    public const int Version = 1;
    public const string MenuTheme = "837_UCCMenuEdit.xvag";

    public static string? File_(string gameDir)
    {
        var p = Path.Combine(gameDir, "u1data", "build", "main", "sound1", "music", MenuTheme);
        return File.Exists(p) ? p : null;
    }

    /// <summary>A game's own home-screen music (sce_sys/snd0.at9, the PS4 plays it behind the game's tile): a RIFF WAVE of
    /// ATRAC9 superframes.</summary>
    public static string? Snd0(string gameDir)
    {
        var p = Path.Combine(gameDir, "sce_sys", "snd0.at9");
        return File.Exists(p) ? p : null;
    }

    /// <summary>The launcher's music from whichever game is set: the collection front end's theme from the first folder
    /// that has it (the collection's, or Uncharted 1 sold on its own), else the home-screen music of the first game sold
    /// on its own that is set (Uncharted 2 or 3 alone have no front-end theme), else null.</summary>
    public static string? Source(IEnumerable<string> themeFolders, IEnumerable<string> ownFolders) =>
        themeFolders.Where(f => f.Length > 0).Select(File_).FirstOrDefault(p => p != null)
        ?? ownFolders.Where(f => f.Length > 0).Select(Snd0).FirstOrDefault(p => p != null);

    /// <summary>The menu theme as a cached stereo WAV, or null when the game files do not have it.</summary>
    public static string? MenuWav(string gameDir, string cacheDir) => File_(gameDir) is { } src ? WavFrom(src, cacheDir) : null;

    /// <summary>A music file (the front end's XVAG theme or a game's snd0.at9) as a cached stereo WAV.</summary>
    public static string WavFrom(string src, string cacheDir)
    {
        var fi = new FileInfo(src);
        var key = $"{Version}|{fi.FullName}|{fi.Length}|{fi.LastWriteTimeUtc.Ticks}";
        var wav = Path.Combine(cacheDir, "music_menu.wav"); var keyFile = Path.Combine(cacheDir, "music.key");
        try { if (File.ReadAllText(keyFile) == key && File.Exists(wav)) return wav; } catch { }
        Directory.CreateDirectory(cacheDir);
        // (on the disk before the key that says it is current: after a power cut a key never stands for a zeroed WAV)
        Store.WriteAtomic(wav, Decode(File.ReadAllBytes(src)));
        Store.WriteAtomic(keyFile, key);
        return wav;
    }

    public static byte[] Decode(byte[] x)
    {
        if (x.Length >= 12 && Encoding.ASCII.GetString(x, 0, 4) == "RIFF" && Encoding.ASCII.GetString(x, 8, 4) == "WAVE") return DecodeAt9(x);
        if (x.Length < 0x40 || Encoding.ASCII.GetString(x, 0, 4) != "XVAG") throw new InvalidDataException("not an XVAG stream");
        int headerSize = BitConverter.ToInt32(x, 4);
        int channels = 0, codec = -1, rate = 48000, samples = 0, sfBytes = 0; byte[]? config = null;
        for (int at = 0x20; at + 8 <= headerSize;)
        {
            var tag = Encoding.ASCII.GetString(x, at, 4); int size = BitConverter.ToInt32(x, at + 4);
            if (size <= 0 || at + 8 + size > headerSize) break;
            if (tag == "fmat") { channels = BitConverter.ToInt32(x, at + 8); codec = BitConverter.ToInt32(x, at + 12); samples = BitConverter.ToInt32(x, at + 16); rate = BitConverter.ToInt32(x, at + 28); }
            else if (tag == "a9in") { sfBytes = BitConverter.ToInt32(x, at + 8); config = x.AsSpan(at + 16, 4).ToArray(); }
            at += 8 + size;
        }
        if (codec != 9 || config == null || channels is < 1 or > 8) throw new InvalidDataException("not an ATRAC9 XVAG");
        return Atrac9(x, headerSize, x.Length, config, rate, samples);
    }

    /// <summary>A PS4 .at9: RIFF WAVE, "fmt " WAVE_FORMAT_EXTENSIBLE with the ATRAC9 version and 4-byte config after
    /// the 22-byte extension (data offset 40 / 44), "fact" (samples), "data" (the superframes).</summary>
    static byte[] DecodeAt9(byte[] x)
    {
        int rate = 48000, samples = 0, dataAt = -1, dataEnd = 0; byte[]? config = null;
        for (int at = 12; at + 8 <= x.Length;)
        {
            var tag = Encoding.ASCII.GetString(x, at, 4); int size = BitConverter.ToInt32(x, at + 4);
            if (size < 0 || at + 8L + size > x.Length) break;
            if (tag == "fmt " && size >= 48 && BitConverter.ToUInt16(x, at + 8) == 0xFFFE)
            {
                rate = BitConverter.ToInt32(x, at + 12);
                config = x.AsSpan(at + 8 + 44, 4).ToArray();
            }
            else if (tag == "fact" && size >= 4) samples = BitConverter.ToInt32(x, at + 8);
            else if (tag == "data") { dataAt = at + 8; dataEnd = at + 8 + size; }
            at += 8 + size + (size & 1);
        }
        if (config == null || dataAt < 0) throw new InvalidDataException("not an ATRAC9 .at9");
        return Atrac9(x, dataAt, dataEnd, config, rate, samples);
    }

    /// <summary>ATRAC9 superframes x[from..to) to a looping 16-bit stereo WAV (quad mixed down).</summary>
    static byte[] Atrac9(byte[] x, int from, int to, byte[] config, int rate, int samples)
    {
        var dec = new LibAtrac9.Atrac9Decoder();
        dec.Initialize(config);
        var cfg = dec.Config;
        int n = cfg.SuperframeSamples, ch = cfg.ChannelCount;
        var pcm = new short[ch][]; for (int c = 0; c < ch; c++) pcm[c] = new short[n];
        var outPcm = new List<short>(samples > 0 ? samples * 2 : 1 << 20);
        var frame = new byte[cfg.SuperframeBytes];
        for (int at = from; at + cfg.SuperframeBytes <= to; at += cfg.SuperframeBytes)
        {
            Buffer.BlockCopy(x, at, frame, 0, frame.Length);
            try { dec.Decode(frame, pcm); }
            catch (Exception) { for (int c = 0; c < ch; c++) Array.Clear(pcm[c]); }   // (one damaged packet: silence, not a stop)
            for (int i = 0; i < n; i++)
            {
                // quad: front left/right 0.6, rear 0.4; stereo and mono as they are
                double l, r;
                if (ch >= 4) { l = 0.6 * pcm[0][i] + 0.4 * pcm[2][i]; r = 0.6 * pcm[1][i] + 0.4 * pcm[3][i]; }
                else if (ch >= 2) { l = pcm[0][i]; r = pcm[1][i]; }
                else l = r = pcm[0][i];
                outPcm.Add((short)Math.Clamp(l, short.MinValue, short.MaxValue)); outPcm.Add((short)Math.Clamp(r, short.MinValue, short.MaxValue));
            }
        }
        int frames = outPcm.Count / 2;
        if (samples > 0 && samples < frames) { frames = samples; outPcm.RemoveRange(frames * 2, outPcm.Count - frames * 2); }
        return Wav(outPcm, rate, frames);
    }

    /// <summary>16-bit stereo WAV with a smpl chunk looping the whole piece.</summary>
    static byte[] Wav(List<short> pcm, int rate, int frames)
    {
        var o = new MemoryStream(); var w = new BinaryWriter(o);
        int data = pcm.Count * 2, smpl = 36 + 24;
        w.Write("RIFF"u8); w.Write(4 + (8 + 16) + (8 + data) + (8 + smpl)); w.Write("WAVE"u8);
        w.Write("fmt "u8); w.Write(16); w.Write((short)1); w.Write((short)2); w.Write(rate); w.Write(rate * 4); w.Write((short)4); w.Write((short)16);
        w.Write("data"u8); w.Write(data); foreach (var s in pcm) w.Write(s);
        w.Write("smpl"u8); w.Write(smpl);
        w.Write(0); w.Write(0); w.Write(1_000_000_000 / rate); w.Write(60); w.Write(0); w.Write(0); w.Write(0); w.Write(1); w.Write(0);
        w.Write(0); w.Write(0); w.Write(0); w.Write(frames - 1); w.Write(0); w.Write(0);
        w.Flush();
        return o.ToArray();
    }
}
