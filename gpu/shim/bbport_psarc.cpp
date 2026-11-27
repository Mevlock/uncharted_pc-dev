// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: files out of the game's PSARC archives (bbport_psarc.h).
#include "bbport_psarc.h"

#include <cstring>
#include <fstream>

#include <miniz.h>

namespace BbPsarc {

namespace {

uint32_t Be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

uint64_t Be40(const uint8_t* p) {
    return (uint64_t(p[0]) << 32) | uint64_t(Be32(p + 1));
}

// The Collection's archives use 64 KiB blocks. A larger block field is a damaged (or not a PS4) archive: the reader
// holds two blocks at a time, so it is bounded (a field of 0xFFFFFFFF asked for twice 4 GiB).
constexpr uint32_t kMaxBlock = 1u << 24;

bool Read(const std::string& path, const std::vector<std::string>& wanted, std::vector<std::vector<uint8_t>>& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    uint8_t head[32];
    in.read(reinterpret_cast<char*>(head), 32);
    if (in.gcount() != 32 || std::memcmp(head, "PSAR", 4) != 0) {
        return false;
    }
    const uint32_t toc_len = Be32(head + 12), entry_size = Be32(head + 16), entries = Be32(head + 20), block = Be32(head + 24);
    if (toc_len < 32 || entry_size < 30 || entries == 0 || block == 0 || block > kMaxBlock || toc_len > (64u << 20)) {
        return false;
    }
    std::vector<uint8_t> toc(toc_len - 32);
    in.read(reinterpret_cast<char*>(toc.data()), std::streamsize(toc.size()));
    if (size_t(in.gcount()) != toc.size() || toc.size() < size_t(entries) * entry_size) {
        return false;
    }
    const size_t width = block <= 0x10000 ? 2 : 3;
    const size_t table_at = size_t(entries) * entry_size;
    const auto block_size = [&](size_t i) {
        uint32_t v = 0;
        if (table_at + (i + 1) * width > toc.size()) {
            return v;
        }
        for (size_t k = 0; k < width; ++k) {
            v = (v << 8) | toc[table_at + i * width + k];
        }
        return v;
    };
    const auto read_entry = [&](uint32_t index, std::vector<uint8_t>& data) {
        const uint8_t* e = &toc[size_t(index) * entry_size];
        size_t b = Be32(e + 16);
        const uint64_t total = Be40(e + 20), offset = Be40(e + 25);
        if (total > (256u << 20)) {
            return false;
        }
        in.clear();
        in.seekg(std::streamoff(offset));
        data.clear();
        std::vector<uint8_t> raw(block), plain(block);
        while (data.size() < total) {
            const uint32_t cs = block_size(b++);
            const size_t want = cs == 0 ? block : cs;
            if (want > block) {
                return false;
            }
            in.read(reinterpret_cast<char*>(raw.data()), std::streamsize(want));
            if (size_t(in.gcount()) != want) {
                return false;
            }
            mz_ulong plain_len = mz_ulong(block);
            if (cs != 0 && cs < block && mz_uncompress(plain.data(), &plain_len, raw.data(), mz_ulong(cs)) == MZ_OK) {
                data.insert(data.end(), plain.begin(), plain.begin() + std::ptrdiff_t(plain_len));
            } else {
                data.insert(data.end(), raw.begin(), raw.begin() + std::ptrdiff_t(want));
            }
        }
        data.resize(size_t(total));
        return true;
    };
    std::vector<uint8_t> manifest;
    if (!read_entry(0, manifest)) {
        return false;
    }
    // The manifest: entry n's path on line n (entry 0 is the manifest itself).
    const std::string text(manifest.begin(), manifest.end());
    std::vector<std::string> names; // names[i]: entry i + 1
    for (size_t start = 0; start <= text.size() && names.size() + 1 < entries;) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        names.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    // The first file: the first entry whose path ends with it. The others: from the same folder (a font's metrics and
    // its atlas are one folder's pair, never one file from each of two copies).
    std::string folder;
    out.assign(wanted.size(), {});
    for (size_t w = 0; w < wanted.size(); ++w) {
        size_t i = 0;
        for (; i < names.size(); ++i) {
            const std::string& name = names[i];
            if (w == 0 ? name.size() >= wanted[0].size() &&
                             name.compare(name.size() - wanted[0].size(), wanted[0].size(), wanted[0]) == 0
                       : name == folder + wanted[w]) {
                break;
            }
        }
        if (i == names.size()) {
            return false;
        }
        if (w == 0) {
            folder = names[i].substr(0, names[i].size() - wanted[0].size());
        }
        if (!read_entry(uint32_t(i + 1), out[w]) || out[w].empty()) {
            return false;
        }
    }
    return true;
}

} // namespace

bool ReadFiles(const std::string& path, const std::vector<std::string>& wanted, std::vector<std::vector<uint8_t>>& out) {
    try {
        return Read(path, wanted, out);
    } catch (...) { // (std::bad_alloc on a file too large for the memory left: not a reason to end the game)
        out.clear();
        return false;
    }
}

} // namespace BbPsarc
