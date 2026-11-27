// SPDX-License-Identifier: GPL-2.0-or-later
// The Naughty Dog .pak texture reader (gpu/shim/bbport_ndpak.h): the PS4 untiling and the BC1 / BC4 blocks on
// made-up textures, then (when the player's game files are on this PC) the games' parchment out of menu.pak against
// the picture the launcher's tools extracted on 2026-11-25 (its hash and a few pixels; the picture itself stays
// out of the repo). ninja -C out/gpu ndpak-test && out/gpu/ndpak-test [menu.pak]
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "gpu/shim/bbport_ndpak.h"

static int failures = 0;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                         \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

/// 64 x 32 pixels of BC1, each block one plain colour (c0 = its index + 1, c1 = 0): where each block lands.
static void Untiling() {
    BbNdPak::Texture t;
    t.format = 0x47;
    t.width = 64;
    t.height = 32;
    const int bw = 16, bh = 8;
    t.data.assign(size_t(bw) * bh * 8, 0);
    for (int i = 0; i < bw * bh; ++i) {
        const unsigned c0 = unsigned(i + 1) << 5; // (in green: 6 bits, up to 63; 128 blocks need more)
        const unsigned c = (c0 & 0x7e0) | ((i >> 6) & 1); // green the low six bits, blue bit 0 the seventh
        t.data[size_t(i) * 8] = uint8_t(c);
        t.data[size_t(i) * 8 + 1] = uint8_t(c >> 8);
    }
    std::vector<uint8_t> rgba;
    CHECK(BbNdPak::Decode(t, rgba));
    CHECK(rgba.size() == 64u * 32u * 4u);
    for (int i = 0; i < bw * bh; ++i) {
        const int tile = i / 64, within = i % 64;
        int mx = 0, my = 0;
        for (int b = 0; b < 3; ++b) {
            mx |= ((within >> (2 * b)) & 1) << b;
            my |= ((within >> (2 * b + 1)) & 1) << b;
        }
        const int bx = (tile % 2) * 8 + mx, by = (tile / 2) * 8 + my;
        const unsigned c = ((unsigned(i + 1) << 5) & 0x7e0) | ((i >> 6) & 1);
        const int g5 = int((c >> 5) & 63), b5 = int(c & 31), g = (g5 << 2) | (g5 >> 4), blue = (b5 << 3) | (b5 >> 2);
        for (int k = 0; k < 16; ++k) {
            const int x = bx * 4 + k % 4, y = 31 - (by * 4 + k / 4);
            const uint8_t* p = &rgba[(size_t(y) * 64 + x) * 4];
            CHECK(p[0] == 0 && p[1] == g && p[2] == blue && p[3] == 255);
        }
    }
}

/// One BC1 block of four colours and one in three-colour mode; one BC4 block in each of its two modes.
static void Blocks() {
    BbNdPak::Texture t;
    t.format = 0x47;
    t.width = t.height = 4;
    // c0 white, c1 black, indices 0 1 2 3 along the first row
    t.data = {0xff, 0xff, 0x00, 0x00, 0b11100100, 0, 0, 0};
    std::vector<uint8_t> rgba;
    CHECK(BbNdPak::Decode(t, rgba));
    const uint8_t* top = &rgba[(3 * 4) * 4]; // (the first row stored is the picture's bottom one)
    CHECK(top[0] == 255 && top[4] == 0 && top[8] == 170 && top[12] == 85);
    // c0 < c1: index 3 transparent black, index 2 the middle
    t.data = {0x00, 0x00, 0xff, 0xff, 0b11100100, 0, 0, 0};
    CHECK(BbNdPak::Decode(t, rgba));
    top = &rgba[(3 * 4) * 4];
    CHECK(top[0] == 0 && top[4] == 255 && top[8] == 127 && top[12] == 0 && top[15] == 0 && top[11] == 255);
    t.format = 0x50;
    t.data = {210, 70, 0b10001000, 0b11000110, 0b11111010, 0, 0, 0}; // indices 0..7 along the first two rows
    CHECK(BbNdPak::Decode(t, rgba));
    top = &rgba[(3 * 4) * 4];
    CHECK(top[0] == 210 && top[4] == 70 && top[8] == 190 && top[12] == 170 && top[3] == 210);
    t.data[0] = 70;
    t.data[1] = 210;
    CHECK(BbNdPak::Decode(t, rgba));
    const uint8_t* second = &rgba[(2 * 4) * 4];
    CHECK(rgba[(3 * 4) * 4 + 8] == 98 && second[8] == 0 && second[12] == 255);
    t.format = 0x99;
    CHECK(!BbNdPak::Decode(t, rgba));
}

/// The games' parchment out of a real menu.pak (the same file in all releases), when there is one.
static void GameParchment(const char* path) {
    std::string pak = path ? path : "";
    if (pak.empty()) {
        const char* env = std::getenv("BB_TEST_MENU_PAK");
        pak = env && env[0] ? env : "D:/Uncharted/EU CUSA02343 v1.02/u1data/build/main/pak19/ps4/menu.pak";
    }
    if (!std::ifstream(pak, std::ios::binary)) {
        std::printf("ndpak-test: no menu.pak at %s: the game parchment check skipped\n", pak.c_str());
        return;
    }
    BbNdPak::Texture t;
    std::string why;
    CHECK(BbNdPak::ReadTexture(pak, "screen-background-color.tga", t, why));
    if (!why.empty()) {
        std::fprintf(stderr, "ndpak-test: %s\n", why.c_str());
    }
    CHECK(t.format == 0x48 && t.width == 2048 && t.height == 1024);
    std::vector<uint8_t> rgba;
    CHECK(BbNdPak::Decode(t, rgba));
    if (rgba.size() != 2048u * 1024u * 4u) {
        return;
    }
    if (const char* dump = std::getenv("BB_TEST_DUMP")) { // (the raw RGBA, to compare by hand)
        std::ofstream(dump, std::ios::binary).write(reinterpret_cast<const char*>(rgba.data()), std::streamsize(rgba.size()));
    }
    // The picture extracted on 2026-11-25 (game_art_LOCAL_ONLY/screen-background-color.png, RGB): FNV-1a of its
    // pixels, and a few of them.
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < rgba.size(); ++i) {
        if (i % 4 != 3) {
            h = (h ^ rgba[i]) * 0x100000001b3ull;
        }
    }
    CHECK(h == 0x4224eab4e8fafc48ull);
    const auto at = [&](int x, int y) { return &rgba[(size_t(y) * 2048 + x) * 4]; };
    const struct { int x, y, r, g, b; } spots[] = {{0, 0, 198, 170, 148}, {1024, 512, 241, 236, 225},
                                                   {2047, 1023, 189, 166, 115}, {100, 900, 211, 188, 165},
                                                   {1500, 37, 214, 197, 165}};
    for (const auto& s : spots) {
        const uint8_t* p = at(s.x, s.y);
        CHECK(p[0] == s.r && p[1] == s.g && p[2] == s.b);
    }
    // a texture not there, and a file that is no pak
    BbNdPak::Texture none;
    CHECK(!BbNdPak::ReadTexture(pak, "no-such-texture.tga", none, why) && why.find("no texture") == 0);
    CHECK(!BbNdPak::ReadTexture(pak + ".missing", "screen-background-color.tga", none, why) && why == "not found");
    std::printf("ndpak-test: the game parchment from %s matches\n", pak.c_str());
}

int main(int argc, char** argv) {
    Untiling();
    Blocks();
    GameParchment(argc > 1 ? argv[1] : nullptr);
    if (failures) {
        std::fprintf(stderr, "ndpak-test: %d failures\n", failures);
        return 1;
    }
    std::printf("ndpak-test: ok\n");
    return 0;
}
