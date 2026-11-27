// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: textures out of a Naughty Dog .pak (bbport_ndpak.h).
#include "bbport_ndpak.h"

#include <algorithm>
#include <cstring>
#include <fstream>

namespace BbNdPak {

namespace {

uint32_t Le32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

bool Known(uint32_t format) {
    return format == 0x47 || format == 0x48 || format == 0x50;
}

/// A block's place in its tile (Morton order: x in the even bits, y in the odd ones).
void Morton(int i, int& x, int& y) {
    x = y = 0;
    for (int b = 0; b < 3; ++b) {
        x |= ((i >> (2 * b)) & 1) << b;
        y |= ((i >> (2 * b + 1)) & 1) << b;
    }
}

void Bc1(const uint8_t* d, uint8_t out[64]) {
    const unsigned c0 = d[0] | (d[1] << 8), c1 = d[2] | (d[3] << 8);
    const uint32_t bits = Le32(d + 4);
    int p[16];
    const auto colour = [&p](int at, unsigned c) {
        // (the bits repeated into the low ones, as GPUs and common decoders widen 5:6:5)
        const int r = int(c >> 11), g = int((c >> 5) & 63), b = int(c & 31);
        p[at * 4] = (r << 3) | (r >> 2);
        p[at * 4 + 1] = (g << 2) | (g >> 4);
        p[at * 4 + 2] = (b << 3) | (b >> 2);
        p[at * 4 + 3] = 255;
    };
    colour(0, c0);
    colour(1, c1);
    for (int ch = 0; ch < 3; ++ch) {
        if (c0 > c1) {
            p[8 + ch] = (2 * p[ch] + p[4 + ch]) / 3;
            p[12 + ch] = (p[ch] + 2 * p[4 + ch]) / 3;
        } else {
            p[8 + ch] = (p[ch] + p[4 + ch]) / 2;
            p[12 + ch] = 0;
        }
    }
    p[11] = 255;
    p[15] = c0 > c1 ? 255 : 0;
    for (int k = 0; k < 16; ++k) {
        const int s = int((bits >> (2 * k)) & 3);
        for (int ch = 0; ch < 4; ++ch) {
            out[k * 4 + ch] = uint8_t(p[s * 4 + ch]);
        }
    }
}

void Bc4(const uint8_t* d, uint8_t out[64]) {
    const int a0 = d[0], a1 = d[1];
    uint64_t bits = 0;
    for (int i = 0; i < 6; ++i) {
        bits |= uint64_t(d[2 + i]) << (8 * i);
    }
    int pal[8] = {a0, a1};
    if (a0 > a1) {
        for (int i = 1; i < 7; ++i) {
            pal[i + 1] = ((7 - i) * a0 + i * a1) / 7;
        }
    } else {
        for (int i = 1; i < 5; ++i) {
            pal[i + 1] = ((5 - i) * a0 + i * a1) / 5;
        }
        pal[6] = 0;
        pal[7] = 255;
    }
    for (int k = 0; k < 16; ++k) {
        const uint8_t v = uint8_t(pal[(bits >> (3 * k)) & 7]);
        out[k * 4] = out[k * 4 + 1] = out[k * 4 + 2] = out[k * 4 + 3] = v;
    }
}

} // namespace

bool ReadTexture(const std::string& path, const std::string& name, Texture& out, std::string& why) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        why = "not found";
        return false;
    }
    in.seekg(0, std::ios::end);
    const uint64_t file_size = uint64_t(in.tellg());
    in.seekg(0);
    uint8_t head[32]{};
    in.read(reinterpret_cast<char*>(head), 32);
    if (in.gcount() != 32) {
        why = "not a Naughty Dog pak";
        return false;
    }
    const uint32_t magic = Le32(head), pages = Le32(head + 16), page_table = Le32(head + 20);
    if (magic != 2681 && magic != 68217 && magic != 2147486329u) {
        why = "not a Naughty Dog pak";
        return false;
    }
    if (pages == 0 || pages > (1u << 20) || uint64_t(page_table) + 12ull * pages > file_size) {
        why = "unexpected pak layout (pages)";
        return false;
    }
    std::vector<uint8_t> table(12ull * pages);
    in.seekg(page_table);
    in.read(reinterpret_cast<char*>(table.data()), std::streamsize(table.size()));
    const uint8_t* last = table.data() + 12ull * (pages - 1);
    const uint64_t base = uint64_t(Le32(last)) + Le32(last + 4);
    if (!in || base == 0 || base > (64u << 20) || base > file_size) {
        why = "unexpected pak layout (page table)";
        return false;
    }
    std::vector<uint8_t> d(base);
    in.seekg(0);
    in.read(reinterpret_cast<char*>(d.data()), std::streamsize(base));
    if (!in) {
        why = "short read";
        return false;
    }
    // Each place the name follows a full source path ("d:/dev/<...>/build/texture2/<...>/<name>"): the first whose
    // descriptor makes sense (the same path also appears in other tables).
    const std::string tail = "/" + name;
    const char* text = reinterpret_cast<const char*>(d.data());
    const auto begin = d.begin(), end = d.end();
    for (auto at = std::search(begin, end, tail.begin(), tail.end()); at != end;
         at = std::search(at + 1, end, tail.begin(), tail.end())) {
        // (the path goes on after the name: "<name>/<hash>"; the descriptor is before its start)
        const size_t name_end = size_t(at - begin) + tail.size();
        size_t start = size_t(at - begin);
        while (start > 0 && d[start - 1] != 0) {
            --start;
        }
        const std::string full(text + start, name_end - start);
        const size_t dev = full.find("d:/dev/");
        if (dev == std::string::npos || full.find("/build/texture2/", dev) == std::string::npos) {
            continue;
        }
        const size_t st = start + dev;
        if (st < 0x38) {
            continue;
        }
        const uint32_t offset = Le32(&d[st - 0x38]), size = Le32(&d[st - 0x30]), format = Le32(&d[st - 0x24]);
        const int w = int(Le32(&d[st - 0x18])), h = int(Le32(&d[st - 0x14]));
        if (!Known(format) || w <= 0 || w > 4096 || h <= 0 || h > 4096 || base + offset + size > file_size) {
            continue;
        }
        const size_t top = size_t(std::max(1, (w + 3) / 4)) * size_t(std::max(1, (h + 3) / 4)) * 8;
        if (top > size) {
            continue;
        }
        out.name = name;
        out.format = format;
        out.width = w;
        out.height = h;
        out.data.resize(top);
        in.seekg(std::streamoff(base + offset));
        in.read(reinterpret_cast<char*>(out.data.data()), std::streamsize(top));
        if (!in) {
            why = "short read (texture data)";
            return false;
        }
        return true;
    }
    why = "no texture " + name + " in it";
    return false;
}

bool Decode(const Texture& t, std::vector<uint8_t>& rgba) {
    if (!Known(t.format) || t.width <= 0 || t.height <= 0) {
        return false;
    }
    const int w = t.width, h = t.height, bw = std::max(1, w / 4), bh = std::max(1, h / 4), tiles_x = std::max(1, bw / 8);
    if (t.data.size() < size_t(bw) * size_t(bh) * 8) {
        return false;
    }
    rgba.assign(size_t(w) * size_t(h) * 4, 0);
    uint8_t block[64];
    for (int i = 0; i < bw * bh; ++i) {
        const int tile = i / 64;
        int mx, my;
        Morton(i % 64, mx, my);
        const int bx = (tile % tiles_x) * 8 + mx, by = (tile / tiles_x) * 8 + my;
        if (bx >= bw || by >= bh) {
            continue;
        }
        if (t.format == 0x50) {
            Bc4(&t.data[size_t(i) * 8], block);
        } else {
            Bc1(&t.data[size_t(i) * 8], block);
        }
        for (int k = 0; k < 16; ++k) {
            const int x = bx * 4 + k % 4, y = h - 1 - (by * 4 + k / 4); // (rows bottom-up)
            if (x >= w || y < 0) {
                continue;
            }
            std::memcpy(&rgba[(size_t(y) * w + x) * 4], &block[k * 4], 4);
        }
    }
    return true;
}

} // namespace BbNdPak
