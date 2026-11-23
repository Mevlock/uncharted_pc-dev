// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: files out of the game's PSARC archives (data.psarc: the games' fonts), read from the player's own game
// folder while the game runs. zlib archives only (the Collection's).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace BbPsarc {

/// Reads the files whose path in the archive ends with each of `wanted` ("/ps4/main.fnt") into `out` (same order).
/// False when the archive cannot be read or one of them is missing. Throws nothing.
bool ReadFiles(const std::string& path, const std::vector<std::string>& wanted, std::vector<std::vector<uint8_t>>& out);

} // namespace BbPsarc
