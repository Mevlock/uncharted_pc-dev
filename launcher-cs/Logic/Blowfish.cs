// SPDX-License-Identifier: GPL-3.0-or-later
namespace Uncharted.Logic;

/// <summary>Blowfish (Schneier), only what the save reader needs: the key schedule and one block decrypted, on
/// big-endian 32-bit halves as OpenSSL's BF_ecb_encrypt takes them.</summary>
public static partial class Blowfish
{
    public sealed class Key
    {
        internal readonly uint[] P = new uint[18];
        internal readonly uint[] S = new uint[1024];
    }

    static uint F(Key k, uint x) =>
        ((k.S[x >> 24] + k.S[256 + ((x >> 16) & 0xFF)]) ^ k.S[512 + ((x >> 8) & 0xFF)]) + k.S[768 + (x & 0xFF)];

    static void Encrypt(Key k, ref uint l, ref uint r)
    {
        for (int i = 0; i < 16; i++) { l ^= k.P[i]; r ^= F(k, l); (l, r) = (r, l); }
        (l, r) = (r, l);
        r ^= k.P[16]; l ^= k.P[17];
    }

    public static void Decrypt(Key k, ref uint l, ref uint r)
    {
        for (int i = 17; i > 1; i--) { l ^= k.P[i]; r ^= F(k, l); (l, r) = (r, l); }
        (l, r) = (r, l);
        r ^= k.P[1]; l ^= k.P[0];
    }

    public static Key Schedule(byte[] key)
    {
        var k = new Key();
        Array.Copy(PiWords, 0, k.P, 0, 18);
        Array.Copy(PiWords, 18, k.S, 0, 1024);
        int j = 0;
        for (int i = 0; i < 18; i++)
        {
            uint d = 0;
            for (int n = 0; n < 4; n++) { d = (d << 8) | key[j]; j = (j + 1) % key.Length; }
            k.P[i] ^= d;
        }
        uint l = 0, r = 0;
        for (int i = 0; i < 18; i += 2) { Encrypt(k, ref l, ref r); k.P[i] = l; k.P[i + 1] = r; }
        for (int i = 0; i < 1024; i += 2) { Encrypt(k, ref l, ref r); k.S[i] = l; k.S[i + 1] = r; }
        return k;
    }

    /// <summary>Test vector check (Schneier's: key 0, plaintext 0 -> 4EF99745 6198DD78).</summary>
    public static bool SelfTest()
    {
        var k = Schedule(new byte[8]);
        uint l = 0, r = 0; Encrypt(k, ref l, ref r);
        if (l != 0x4EF99745u || r != 0x6198DD78u) return false;
        Decrypt(k, ref l, ref r);
        return l == 0 && r == 0;
    }
}
