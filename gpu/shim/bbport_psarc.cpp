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

} // namespace

bool ReadFiles(const std::string& path, const std::vector<std::string>& wanted, std::vector<std::vector<uint8_t>>& out) {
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
    if (toc_len < 32 || entry_size < 30 || entries == 0 || block == 0 || toc_len > (64u << 20)) {
        return false;
    }
    std::vector<uint8_t> toc(toc_len - 32);
    in.read(reinterpret_cast<char*>(toc.data()), std::streamsize(toc.size()));
    if (size_t(in.gcount()) != toc.size() || toc.size() < size_t(entries) * entry_size) {
        return false;
    }
    const size_t width = block <= 0x10000 ? 2 : block <= 0x1000000 ? 3 : 4;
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
    const std::string names(manifest.begin(), manifest.end());
    out.assign(wanted.size(), {});
    size_t start = 0;
    uint32_t index = 1;
    bool all = true;
    while (start <= names.size() && index < entries) {
        size_t end = names.find('\n', start);
        if (end == std::string::npos) {
            end = names.size();
        }
        const std::string name = names.substr(start, end - start);
        for (size_t w = 0; w < wanted.size(); ++w) {
            if (name.size() >= wanted[w].size() && name.compare(name.size() - wanted[w].size(), wanted[w].size(), wanted[w]) == 0) {
                if (!read_entry(index, out[w])) {
                    return false;
                }
            }
        }
        ++index;
        start = end + 1;
    }
    for (const auto& d : out) {
        all = all && !d.empty();
    }
    return all;
}

} // namespace BbPsarc
