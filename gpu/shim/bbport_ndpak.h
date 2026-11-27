// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: textures out of a Naughty Dog .pak (the Collection's front end, u1data/build/main/pak19/ps4/menu.pak), read
// from the player's own game folder while the game runs; nothing of the games' art is in the port.
//
// The layout, as the launcher reads it (launcher-cs Logic/GameArt.cs; after the reading of alphaZomega's
// fmt_nd_pak Noesis plugin, no code taken from it): a header (magic, page count at 16, page table offset at 20), a
// table of 12-byte pages; the texture descriptors lie before each texture's full source path ("d:/dev/.../build/
// texture2/....tga"): data offset -0x38, data size -0x30, DXGI format -0x24, width -0x18, height -0x14; a texture's
// data follows the pak's last page. PS4 tiling: 8x8-block tiles in rows, Morton order inside a tile; picture rows
// stored bottom-up. BC1 colour (DXGI 0x47, 0x48 sRGB) and BC4 masks (0x50).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace BbNdPak {

struct Texture {
    std::string name;    // its file name ("screen-background-color.tga")
    uint32_t format = 0; // DXGI: 0x47 / 0x48 BC1, 0x50 BC4
    int width = 0, height = 0;
    std::vector<uint8_t> data; // the top mip as stored (tiled blocks)
};

/// The texture named `name` (a file name: "screen-background-color.tga") from the pak at `path`: only the header,
/// the pages and the texture's top mip are read. False with `why` set when the pak or the texture cannot be read.
bool ReadTexture(const std::string& path, const std::string& name, Texture& out, std::string& why);

/// The top mip as RGBA, top row first (BC4: its one channel in R, G, B and A). False for a format not known.
bool Decode(const Texture& texture, std::vector<uint8_t>& rgba);

} // namespace BbNdPak
