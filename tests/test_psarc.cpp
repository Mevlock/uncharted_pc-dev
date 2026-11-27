// SPDX-License-Identifier: GPL-2.0-or-later
// The PSARC reader (gpu/shim/bbport_psarc.h) on made-up archives: a file pair from one folder when another copy is
// listed first, a damaged block-size field (it asked for twice 4 GiB and ended the game with std::bad_alloc), a
// missing file, then (when given) a real data.psarc: its main.fnt / main_00.tga or game3 pair.
// ninja -C out/gpu psarc-test && out/gpu/psarc-test [data.psarc]
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include <miniz.h>

#include "gpu/shim/bbport_psarc.h"

static int failures = 0;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                         \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

static void Put32(std::vector<uint8_t>& v, size_t at, uint32_t x) {
    for (int i = 0; i < 4; ++i) {
        v[at + i] = uint8_t(x >> (24 - 8 * i));
    }
}

static void Put40(std::vector<uint8_t>& v, size_t at, uint64_t x) {
    for (int i = 0; i < 5; ++i) {
        v[at + i] = uint8_t(x >> (32 - 8 * i));
    }
}

/// An archive of `files` (the manifest made from their names), each in one zlib block (64 KiB blocks);
/// `block_field` is written as the header's block size.
static std::string Make(const std::vector<std::pair<std::string, std::string>>& files, uint32_t block_field,
                        const char* name) {
    const uint32_t entry_size = 30;
    std::string manifest;
    for (size_t i = 0; i < files.size(); ++i) {
        manifest += (i ? "\n" : "") + files[i].first;
    }
    std::vector<std::string> contents{manifest};
    for (const auto& f : files) {
        contents.push_back(f.second);
    }
    const uint32_t entries = uint32_t(contents.size());
    const uint32_t toc_len = 32 + entries * entry_size + entries * 2;
    std::vector<uint8_t> head(toc_len, 0);
    std::memcpy(head.data(), "PSAR", 4);
    Put32(head, 12, toc_len);
    Put32(head, 16, entry_size);
    Put32(head, 20, entries);
    Put32(head, 24, block_field);
    std::vector<uint8_t> body;
    for (uint32_t e = 0; e < entries; ++e) {
        const std::string& c = contents[e];
        mz_ulong packed_len = mz_compressBound(mz_ulong(c.size()));
        std::vector<uint8_t> packed(packed_len);
        mz_compress(packed.data(), &packed_len, reinterpret_cast<const uint8_t*>(c.data()), mz_ulong(c.size()));
        const size_t entry = 32 + size_t(e) * entry_size;
        Put32(head, entry + 16, e);                // its first block
        Put40(head, entry + 20, c.size());         // its size
        Put40(head, entry + 25, toc_len + body.size()); // its offset
        const size_t table = 32 + size_t(entries) * entry_size + size_t(e) * 2;
        head[table] = uint8_t(packed_len >> 8);
        head[table + 1] = uint8_t(packed_len);
        body.insert(body.end(), packed.begin(), packed.begin() + std::ptrdiff_t(packed_len));
    }
    const std::string path = std::string(name);
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(head.data()), std::streamsize(head.size()));
    out.write(reinterpret_cast<const char*>(body.data()), std::streamsize(body.size()));
    return path;
}

static std::string Text(const std::vector<uint8_t>& v) {
    return std::string(v.begin(), v.end());
}

int main(int argc, char** argv) {
    const std::vector<std::pair<std::string, std::string>> files{
        {"data/other/ps4/main_00.tga", "OTHER ATLAS"},
        {"data/fonts/ps4/main.fnt", "FONT METRICS"},
        {"data/fonts/ps4/main_00.tga", "FONT ATLAS"},
        {"data/late/ps4/main.fnt", "LATE METRICS"},
    };
    std::vector<std::vector<uint8_t>> data;

    // The pair from the first .fnt's folder (the .tga listed first elsewhere and the later .fnt are passed over).
    const std::string good = Make(files, 0x10000, "psarc_test_good.psarc");
    CHECK(BbPsarc::ReadFiles(good, {"/ps4/main.fnt", "/ps4/main_00.tga"}, data));
    CHECK(data.size() == 2 && Text(data[0]) == "FONT METRICS" && Text(data[1]) == "FONT ATLAS");

    // A file the archive does not have.
    CHECK(!BbPsarc::ReadFiles(good, {"/ps4/main.fnt", "/ps4/game3_00.tga"}, data));
    // The .tga only in another folder than the .fnt.
    CHECK(!BbPsarc::ReadFiles(good, {"/late/ps4/main.fnt", "/ps4/main_00.tga"}, data));

    // A damaged block-size field: refused, not std::bad_alloc.
    for (const uint32_t block : {0xFFFFFFFFu, 0x40000000u, 0x01000001u}) {
        const std::string bad = Make(files, block, "psarc_test_bad.psarc");
        CHECK(!BbPsarc::ReadFiles(bad, {"/ps4/main.fnt", "/ps4/main_00.tga"}, data));
    }
    std::remove("psarc_test_good.psarc");
    std::remove("psarc_test_bad.psarc");

    if (argc > 1) {
        const bool main_pair = BbPsarc::ReadFiles(argv[1], {"/ps4/main.fnt", "/ps4/main_00.tga"}, data);
        const bool game3_pair = main_pair || BbPsarc::ReadFiles(argv[1], {"/game3.fnt", "/game3_00.tga"}, data);
        CHECK(game3_pair && data.size() == 2 && Text(data[0]).rfind("info ", 0) == 0 && data[1].size() > 18);
        std::printf("%s: %s, %zu + %zu bytes\n", argv[1], main_pair ? "main" : "game3", data[0].size(),
                    data.size() > 1 ? data[1].size() : size_t(0));
    }
    if (failures) {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    std::printf("psarc-test: ok\n");
    return 0;
}
