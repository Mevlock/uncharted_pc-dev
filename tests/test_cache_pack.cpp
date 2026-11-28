// SPDX-FileCopyrightText: Copyright 2026 bbport
// SPDX-License-Identifier: GPL-2.0-or-later
// The shader pack (gpu/shadps4/video_core/cache_pack.cpp) and the cache archive reader (common/serdes.h) without the
// game: a pack held by another program while it is reopened, a compaction that loses a record, a newer build's pack,
// appends racing a clear, a close racing appends, and short archives. ninja -C out/gpu cache-pack-test.

#include "common/serdes.h"
#include "video_core/cache_pack.h"

#include <xxhash.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;
using Storage::Pack::PackFile;

static int failures = 0;
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                                \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

static fs::path Fresh(const char* name) {
    const fs::path dir = fs::temp_directory_path() / "bb_cache_pack_test" / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    return dir;
}

static std::vector<uint8_t> Bytes(const fs::path& p) {
#ifdef _WIN32
    // Every share mode: the pack may be open here (with delete access), which a plain ifstream does not share.
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return {};
    }
    LARGE_INTEGER size{};
    GetFileSizeEx(h, &size);
    std::vector<uint8_t> data(size_t(size.QuadPart));
    DWORD got = 0;
    ReadFile(h, data.data(), DWORD(data.size()), &got, nullptr);
    CloseHandle(h);
    data.resize(got);
    return data;
#else
    std::ifstream in{p, std::ios::binary};
    return {std::istreambuf_iterator<char>(in), {}};
#endif
}

static void WriteBytes(const fs::path& p, const std::vector<uint8_t>& data) {
    std::ofstream out{p, std::ios::binary | std::ios::trunc};
    out.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
}

static void PutN(PackFile& pack, int n, int from = 0) {
    for (int i = from; i < from + n; ++i) {
        const std::string name = "blob" + std::to_string(i);
        std::vector<uint8_t> data(200 + i % 50, uint8_t(i));
        CHECK(pack.Put(1, name, data.data(), data.size()));
    }
}

#ifdef _WIN32
/// Another program holding the pack the way the launcher's old read did (read sharing only), for `ms` (0: until the
/// returned handle is closed).
static HANDLE HoldWithoutSharing(const fs::path& p) {
    return CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                       nullptr);
}

static void TestReopenWhileHeld() {
    const auto dir = Fresh("reopen");
    const auto path = dir / "shaders.pack";
    {
        // The open itself while another program holds the file for a moment: tried again, it gets it.
        { PackFile pack; CHECK(pack.Open(path, true).ok); PutN(pack, 10); }
        HANDLE h = HoldWithoutSharing(path);
        CHECK(h != INVALID_HANDLE_VALUE);
        std::thread release{[h] {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            CloseHandle(h);
        }};
        PackFile pack;
        const auto st = pack.Open(path, true);
        release.join();
        CHECK(st.ok && st.writer && st.live == 10);
    }
    {
        // Clear while another program takes the file for a moment, right while the pack's handles are closed for the
        // rename (the launcher's old read at that moment): the rename fails, the old file is reopened once it is
        // free (tried again) and emptied in place; the cleared pack is usable.
        PackFile pack;
        CHECK(pack.Open(path, true).ok);
        std::thread release;
        pack.test_before_replace = [&] {
            HANDLE h = HoldWithoutSharing(path);
            CHECK(h != INVALID_HANDLE_VALUE);
            release = std::thread{[h] {
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                CloseHandle(h);
            }};
        };
        const uint64_t old_id = pack.Id();
        const bool cleared = pack.Clear();
        release.join();
        pack.test_before_replace = nullptr;
        CHECK(cleared);
        CHECK(!pack.LostHandles());
        CHECK(pack.IsOpen());
        CHECK(pack.Id() != old_id && pack.Count() == 0);
        CHECK(PackFile::ReadId(path) == pack.Id());
        PutN(pack, 3);
        CHECK(pack.Count() == 3);
        CHECK(pack.Sync());
        std::vector<uint8_t> out;
        CHECK(pack.Get(1, "blob1", out) && out.size() == 201);
        // A compaction the same way.
        pack.test_before_replace = [&] {
            HANDLE h = HoldWithoutSharing(path);
            release = std::thread{[h] {
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                CloseHandle(h);
            }};
        };
        CHECK(!pack.Compact()); // not renamed: the old file kept, reopened
        release.join();
        pack.test_before_replace = nullptr;
        CHECK(pack.IsOpen() && !pack.LostHandles() && pack.Count() == 3);
        CHECK(pack.Get(1, "blob2", out) && out.size() == 202);
        CHECK(pack.Compact());
        CHECK(pack.Get(1, "blob2", out) && out.size() == 202);
    }
    {
        // Held for longer than the retries: the pack is closed for the session, not left open without handles.
        PackFile pack;
        CHECK(pack.Open(path, true).ok);
        // Read sharing only, and kept: the rename over it fails and so does every reopen of the old file for writing.
        HANDLE h = INVALID_HANDLE_VALUE;
        pack.test_before_replace = [&] { h = HoldWithoutSharing(path); };
        const auto t0 = std::chrono::steady_clock::now();
        const bool cleared = pack.Clear();
        const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        CHECK(h != INVALID_HANDLE_VALUE);
        CHECK(s > 0.5 && s < 5.0); // tried again for about a second
        pack.test_before_replace = nullptr;
        CHECK(!cleared);
        CHECK(pack.LostHandles());
        CHECK(!pack.IsOpen());
        std::vector<uint8_t> data(16, 1), out;
        CHECK(!pack.Put(1, "x", data.data(), data.size()));
        CHECK(!pack.Get(1, "blob1", out));
        CHECK(!pack.Sync());
        CHECK(!pack.Clear());
        CloseHandle(h);
        pack.Close();
        // The next start finds the file as it was (nothing written to it meanwhile).
        PackFile again;
        const auto st = again.Open(path, true);
        CHECK(st.ok);
    }
}
#endif

static void TestCompactionLosingARecordGivesANewId() {
    const auto dir = Fresh("compact");
    const auto path = dir / "shaders.pack";
    PackFile pack;
    CHECK(pack.Open(path, true).ok);
    PutN(pack, 20);
    CHECK(pack.Sync());
    const uint64_t id = pack.Id();
    CHECK(pack.Compact());
    CHECK(pack.Id() == id); // nothing lost: the same id (its prepared markers still count)
    CHECK(pack.Count() == 20);
    // One record's data changed on the disk after the open (another program, a failing drive).
    {
        auto bytes = Bytes(path);
        const std::string needle = "blob7";
        const auto it = std::search(bytes.begin(), bytes.end(), needle.begin(), needle.end());
        CHECK(it != bytes.end());
        *(it + needle.size() + 3) ^= 0xFF;
#ifdef _WIN32
        HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(h != INVALID_HANDLE_VALUE);
        DWORD put = 0;
        WriteFile(h, bytes.data(), DWORD(bytes.size()), &put, nullptr);
        CloseHandle(h);
#else
        WriteBytes(path, bytes);
#endif
    }
    CHECK(pack.Compact());
    CHECK(pack.Id() != id); // a record was lost: what was prepared from it may be missing
    CHECK(pack.Count() == 19);
    CHECK(PackFile::ReadId(path) == pack.Id());
    pack.Close();
    PackFile again;
    const auto st = again.Open(path, true);
    CHECK(st.ok && st.live == 19 && st.bad_records == 0 && again.Id() == PackFile::ReadId(path));
}

/// A header as cache_pack.cpp writes it, of another format version.
static std::vector<uint8_t> Header(uint32_t version, uint64_t id) {
    std::vector<uint8_t> h(64, 0);
    std::memcpy(h.data(), "BBSHPACK", 8);
    std::memcpy(h.data() + 8, &version, 4);
    const uint32_t size = 64;
    std::memcpy(h.data() + 12, &size, 4);
    std::memcpy(h.data() + 16, &id, 8);
    std::memcpy(h.data() + 32, Storage::Pack::PortName, std::strlen(Storage::Pack::PortName));
    const uint64_t hash = XXH3_64bits(h.data(), 56);
    std::memcpy(h.data() + 56, &hash, 8);
    return h;
}

static void TestNewerFormatIsSetAside() {
    const auto dir = Fresh("version");
    const auto path = dir / "shaders.pack";
    // A newer build's pack (format version 2, with a record's worth of bytes after it).
    auto newer = Header(Storage::Pack::FormatVersion + 1, 0x1234);
    newer.resize(4096, 0xAB);
    WriteBytes(path, newer);
    {
        PackFile pack;
        const auto st = pack.Open(path, true);
        CHECK(st.ok && st.set_aside_version == Storage::Pack::FormatVersion + 1 && !st.replaced);
        CHECK(Bytes(PackFile::SetAsidePath(path, Storage::Pack::FormatVersion + 1)) == newer); // kept, unchanged
        CHECK(PackFile::ReadId(path) == pack.Id() && pack.Id() != 0);
        PutN(pack, 5);
    }
    {
        // The same build again: nothing to set aside, its own pack used.
        PackFile pack;
        const auto st = pack.Open(path, true);
        CHECK(st.ok && st.set_aside_version == 0 && !st.restored && st.live == 5);
    }
    // This build's pack set aside by an older one (as this build set the newer one aside), the older build's pack in
    // its place: put back, the older one's (which this build cannot read) made way.
    {
        const auto mine = PackFile::SetAsidePath(path, Storage::Pack::FormatVersion);
        fs::rename(path, mine);
        WriteBytes(path, Header(0, 0x77)); // format version 0: older
        PackFile pack;
        const auto st = pack.Open(path, true);
        CHECK(st.ok && st.restored && st.live == 5 && !fs::exists(mine));
    }
    {
        // No pack at all, this build's set aside: put back too.
        const auto mine = PackFile::SetAsidePath(path, Storage::Pack::FormatVersion);
        fs::rename(path, mine);
        PackFile pack;
        const auto st = pack.Open(path, true);
        CHECK(st.ok && st.restored && st.live == 5);
    }
    {
        // An older format version without a set-aside pack of this one: made new as before.
        WriteBytes(path, Header(0, 0x99));
        PackFile pack;
        const auto st = pack.Open(path, true);
        CHECK(st.ok && st.replaced && st.live == 0);
    }
}

static void TestAppendsRacingClear() {
    // An append (write lock, then the index lock) and a clear at the same time: the two locks are always taken in
    // the same order (before: the clear took them the other way round, a deadlock). Each clear waits until the
    // writer got through 20 more appends since the last one, so the two keep overlapping while neither
    // can shut the other out (back-to-back clears could take the locks again and again before the writer, as the
    // lock is not fair; the game clears once per session). No progress for 10 s on either side is a deadlock.
    const auto dir = Fresh("race");
    const auto path = dir / "shaders.pack";
    PackFile pack;
    CHECK(pack.Open(path, true).ok);
    std::atomic<int> progress{0};
    std::thread writer{[&] {
        for (int i = 0; i < 4000; ++i) {
            std::vector<uint8_t> data(64, uint8_t(i));
            pack.Put(1, "w" + std::to_string(i), data.data(), data.size());
            pack.Erase(1, "w" + std::to_string(i - 1));
            progress.store(i + 1);
        }
    }};
    int clears = 0;
    bool stuck = false;
    for (int seen = 0; seen < 4000 && !stuck;) {
        const auto wait_from = std::chrono::steady_clock::now();
        const int want = seen + 20 < 4000 ? seen + 20 : 4000; // about 200 clears (each renames a file: ms)
        while (progress.load() < want) {
            if (std::chrono::steady_clock::now() - wait_from > std::chrono::seconds(10)) {
                stuck = true; // the writer made no progress: deadlocked (or the clear before left it stuck)
                break;
            }
            std::this_thread::yield();
        }
        seen = progress.load();
        if (!stuck && seen < 4000) {
            CHECK(pack.Clear()); // returns: the clear itself got both locks while the writer was appending
            ++clears;
        }
    }
    CHECK(!stuck); // no deadlock
    if (stuck) {
        std::printf("  writer stuck at %d of 4000 after %d clears\n", progress.load(), clears);
        std::fflush(stdout);
        std::_Exit(1); // joining a deadlocked thread would hang the test
    }
    writer.join();
    CHECK(clears > 0);
    CHECK(pack.Sync());
    pack.Close();
    PackFile again;
    const auto st = again.Open(path, true);
    CHECK(st.ok && st.bad_records == 0);
}

static void TestCloseRacingAppends() {
    const auto dir = Fresh("close");
    const auto path = dir / "shaders.pack";
    for (int round = 0; round < 20; ++round) {
        PackFile pack;
        CHECK(pack.Open(path, true).ok);
        std::atomic<bool> go{true};
        std::thread writer{[&] {
            for (int i = 0; go; ++i) {
                std::vector<uint8_t> data(128, uint8_t(i));
                if (!pack.Put(1, "c" + std::to_string(i), data.data(), data.size())) {
                    break; // closed
                }
            }
        }};
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        pack.Close();
        go = false;
        writer.join();
        CHECK(!pack.IsOpen());
    }
    PackFile again;
    const auto st = again.Open(path, true);
    CHECK(st.ok && st.bad_records == 0);
}

static void TestShortArchive() {
    // A blob shorter than its fields: the reader marks the archive failed (zeros read), never asserts.
    std::vector<uint8_t> data{1, 2, 3};
    Serialization::Archive ar{std::move(data)};
    Serialization::Reader r{ar};
    uint32_t a = 0xFFFFFFFF;
    r.Read(a);
    CHECK(ar.Failed() && a == 0);
    // A vector count far over the bytes left: failed at once (not billions of elements made).
    Serialization::Archive big;
    Serialization::Writer w{big};
    w.Write(size_t(1) << 40);
    Serialization::Archive in{big.TakeOff()};
    Serialization::Reader rin{in};
    std::vector<uint32_t> v;
    rin.Read(v);
    CHECK(in.Failed() && v.empty());
    // A string longer than the archive.
    Serialization::Archive s;
    Serialization::Writer ws{s};
    ws.Write(size_t(100));
    Serialization::Archive sin{s.TakeOff()};
    Serialization::Reader rs{sin};
    std::string str;
    rs.Read(str);
    CHECK(sin.Failed() && str.empty());
    // Advance past the end.
    Serialization::Archive adv{std::vector<uint8_t>(8)};
    CHECK(adv.Has(8) && !adv.Has(9));
    adv.Advance(9);
    CHECK(adv.Failed());
    // A sound archive reads back.
    Serialization::Archive ok;
    Serialization::Writer wo{ok};
    wo.Write(uint32_t(7));
    wo.Write(std::vector<uint32_t>{1, 2, 3});
    Serialization::Archive okin{ok.TakeOff()};
    Serialization::Reader ro{okin};
    uint32_t seven = 0;
    std::vector<uint32_t> three;
    ro.Read(seven);
    ro.Read(three);
    CHECK(!okin.Failed() && seven == 7 && three.size() == 3 && three[2] == 3);
}

int main() {
#ifdef _WIN32
    TestReopenWhileHeld();
#endif
    TestCompactionLosingARecordGivesANewId();
    TestNewerFormatIsSetAside();
    TestAppendsRacingClear();
    TestCloseRacingAppends();
    TestShortArchive();
    std::printf("%s\n", failures ? "cache pack test FAILED" : "cache pack test passed");
    return failures ? 1 : 0;
}
