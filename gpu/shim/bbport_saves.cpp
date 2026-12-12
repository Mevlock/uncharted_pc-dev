// SPDX-License-Identifier: GPL-2.0-or-later
// The overlay's save slots for the campaign save (SAVEDATA0<game>0, the save Continue loads), kept beside the
// saves in <title>.backups/u<game>/:
//   slot1..slot5   copies the player makes (Save here) and puts back (Load)
//   before-load    the campaign save as it was before the last Load
//   story          the story save: the campaign save as reached by playing on. Each time the game closes its
//                  campaign save, the new checkpoint is compared with the story save's: the next checkpoints of
//                  the same chapter, or the start of the next chapter from the end of the last one, move the
//                  story save along; anything else (Chapter Select back or ahead, a new game) leaves it where
//                  it is, and only loading it again or "Make this my story save" lets it follow again.
// Loading puts a copy back while the game is not running: the game restarts and the restore happens before its
// first save mount (runtime_savedata.c). The profile save (SAVEDATA0<game>P: treasures, unlocks) is never touched.
//
// The checkpoint comes from the campaign save itself: its body is Blowfish-encrypted (32-bit words little-endian)
// after a 12-byte header, and the decrypted data holds the task (checkpoint) id at 0x9a8.
#include "bbport_saves.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <system_error>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include <fmt/format.h>
#include <openssl/blowfish.h>

#include "bbport_i18n.h"
#include "bbport_thumbnail.h"
#include "video_core/renderer_vulkan/vk_vram.h"

extern "C" {
int runtime_savedata_dir(char* out, size_t size);
int runtime_savedata_mounted(void);
int runtime_savedata_trash_save(const char* dir); // runtime_savedata.c: a save of the game to savedata-deleted
int bbport_saves_trash_undo(int index);
void runtime_restart(void);
void runtime_checkpoint_request(uint32_t task);
int runtime_checkpoint_practice(void);
void runtime_checkpoint_set_practice(int on);
int runtime_checkpoint_result(void);
int runtime_checkpoint_available(void);
}

namespace fs = std::filesystem;
using BbI18n::T;

namespace {

struct TaskRow {
    int game;
    uint32_t task;
    int number, chapter;
    const char* chapter_title;
    const char* name;
};
const TaskRow tasks[] = {
#include "bbport_checkpoints.inc"
};

const unsigned char blowfish_key[20] = {0x28, 0x53, 0x48, 0x5b, 0x40, 0x32, 0x3e, 0x72, 0x36, 0x32,
                                        0x25, 0x35, 0x2b, 0x51, 0x4b, 0x70, 0x79, 0x7c, 0x67, 0x36};
constexpr size_t task_offset = 0x9a8;  // in the decrypted body
constexpr size_t header_size = 0xc;
// The story save follows into the next chapter only from its last checkpoints (Chapter Select from the middle of
// a chapter to the next one is a skip).
constexpr int chapter_end_checkpoints = 2;

std::recursive_mutex lock;
BbSaves::Checkpoint current;
fs::file_time_type current_time{};
std::chrono::steady_clock::time_point current_checked{};

// A path as UTF-8 text (C++20's u8string() is a std::u8string).
std::string Utf8(const fs::path& path) {
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}
// A file's bytes (`max` at most, from `offset`), read with write and delete sharing on Windows: the game's commit of a
// save (a replace, runtime_file.c) goes through while this reads it. False when it cannot be read.
bool ReadShared(const fs::path& path, std::string& out, uint64_t offset = 0, size_t max = SIZE_MAX) {
    out.clear();
#ifdef _WIN32
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER at;
    at.QuadPart = static_cast<LONGLONG>(offset);
    bool ok = SetFilePointerEx(h, at, nullptr, FILE_BEGIN) != 0;
    char buffer[65536];
    while (ok && out.size() < max) {
        DWORD n = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(sizeof(buffer), max - out.size()));
        ok = ReadFile(h, buffer, want, &n, nullptr) != 0;
        if (!ok || n == 0) {
            break;
        }
        out.append(buffer, n);
    }
    CloseHandle(h);
    return ok;
#else
    std::ifstream f(path, std::ios::binary);
    if (!f || !f.seekg(static_cast<std::streamoff>(offset))) {
        return false;
    }
    char buffer[65536];
    while (out.size() < max && f) {
        f.read(buffer, static_cast<std::streamsize>(std::min<size_t>(sizeof(buffer), max - out.size())));
        out.append(buffer, static_cast<size_t>(f.gcount()));
    }
    return !f.bad();
#endif
}
// A file's data on the disk (FlushFileBuffers / fsync): a copy renamed into place after a power cut then has its data,
// not zeros (NTFS journals the rename, not the data).
bool FlushFile(const fs::path& path) {
#ifdef _WIN32
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    const bool ok = FlushFileBuffers(h) != 0;
    CloseHandle(h);
    return ok;
#else
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        return false;
    }
    const bool ok = ::fsync(fd) == 0;
    ::close(fd);
    return ok;
#endif
}
// Every file under `dir` flushed; false when one could not be.
bool FlushTree(const fs::path& dir) {
    std::error_code ec;
    bool ok = true;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        std::error_code type_ec;
        if (it->is_regular_file(type_ec)) {
            ok = FlushFile(it->path()) && ok;
        }
    }
    return ok && !ec;
}
// A small state file (active.txt, name.txt, a request) written whole: a temporary file, flushed, renamed over it. A
// crash or a power cut leaves the old one or the new one. False when it could not be written.
bool WriteSmall(const fs::path& path, const std::string& text) {
    std::error_code ec;
    const fs::path temp = path.parent_path() / (path.filename().native() + fs::path(".bbwrite").native());
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << text;
        out.close();
        if (!out) {
            fs::remove(temp, ec);
            return false;
        }
    }
    if (!FlushFile(temp)) {
        fs::remove(temp, ec);
        return false;
    }
    fs::rename(temp, path, ec);
    if (ec) {
        fs::remove(temp, ec);
        return false;
    }
    return true;
}
// A file's first line, read with sharing ("" none).
std::string FirstLine(const fs::path& path) {
    std::string text;
    if (!ReadShared(path, text, 0, 4096)) {
        return {};
    }
    text = text.substr(0, text.find('\n'));
    text.erase(text.find_last_not_of("\r ") + 1);
    return text;
}

fs::path SavesDir() {
    char dir[700];
    runtime_savedata_dir(dir, sizeof(dir));
    return fs::u8path(dir);
}
// The name a save has inside a slot folder: always the first campaign save's (SAVEDATA0<game>0), whichever
// playthrough it was copied from, so slots made before several playthroughs read the same.
std::string SlotName(int game) {
    return "SAVEDATA0" + std::to_string(game) + "0";
}
fs::path GameBackups(int game) {
    fs::path saves = SavesDir();
    return saves.parent_path() / (Utf8(saves.filename()) + ".backups") / ("u" + std::to_string(game));
}

// Playthroughs: the games keep several campaign saves, as on the console (SAVEDATA0<game>0 to 9; "New save" in the
// game's list makes the next). The one the game plays on is the one it opened last (bbport_saves_before_mount),
// kept in active.txt across starts; the slots, the undo copy and Load work on it, and each playthrough has its own
// story save. A campaign save's last digit is its playthrough.
int CampaignDigit(int game, const std::string& dir) {
    const std::string prefix = "SAVEDATA0" + std::to_string(game);
    if (dir.size() != prefix.size() + 1 || dir.compare(0, prefix.size(), prefix) != 0) {
        return -1;
    }
    const char c = dir.back();
    return c >= '0' && c <= '9' ? c - '0' : -1;
}
std::string CampaignName(int game, int digit) {
    return "SAVEDATA0" + std::to_string(game) + std::to_string(digit);
}
fs::path ActiveFile(int game) {
    return GameBackups(game) / "active.txt";
}
int active_digit = -1; // read from active.txt once, then kept here; guarded by `lock`
// In practice mode: the campaign save the game plays on there (a practice copy; -1 none yet). Never the game in play of
// the player's own saves (active.txt): those stay as they were. Guarded by `lock`.
int practice_digit = -1;
// The campaign save in play, also for the save pictures (taken on the render threads): under a lock of its own, as
// `lock` is held through save copies (a load, practice mode starting) and a picture would wait that long.
std::mutex active_name_mutex;
std::string active_name; // "SAVEDATA031"; empty until known
// Chapter Select or New Game picked over this game (bbport_saves_fresh_start): its picture goes once the game writes
// it (a declined question changes nothing). Guarded by `lock`.
std::string fresh_pick;
// The Saves page's Load: the save made the newest for Continue, and its own time, put back once the game has read it
// (its "saved" date stays the real one). Guarded by `lock`.
std::string continue_name;
fs::file_time_type continue_time{};
int RememberActive(int game, int digit) {
    active_digit = digit;
    std::scoped_lock name_lock{active_name_mutex};
    active_name = "SAVEDATA0" + std::to_string(game) + std::to_string(digit);
    return digit;
}
int ActiveDigit(int game) {
    if (active_digit >= 0) {
        return active_digit;
    }
    const std::string line = FirstLine(ActiveFile(game));
    const int d0 = line.size() == 1 && line[0] >= '0' && line[0] <= '9' ? line[0] - '0' : -1;
    if (d0 >= 0) {
        return RememberActive(game, d0);
    }
    int d;
    // Not recorded yet: the newest campaign save (the one Continue loads), else the first.
    std::error_code ec;
    fs::file_time_type newest{};
    d = 0;
    for (int i = 0; i <= 9; ++i) {
        const auto t = fs::last_write_time(SavesDir() / CampaignName(game, i) / "USR-DATA", ec);
        if (!ec && t > newest) {
            newest = t;
            d = i;
        }
    }
    return RememberActive(game, d);
}
void SetActiveDigit(int game, int digit) {
    if (digit < 0 || digit > 9 || digit == active_digit) {
        return;
    }
    RememberActive(game, digit);
    std::error_code ec;
    fs::create_directories(GameBackups(game), ec);
    if (!WriteSmall(ActiveFile(game), std::to_string(digit) + "\n")) {
        std::printf("Save slots: %s could not be written\n", Utf8(ActiveFile(game)).c_str());
    }
    std::printf("Save slots: the game plays on %s\n", CampaignName(game, digit).c_str());
}
// The campaign save the game plays on.
std::string ActiveName(int game) {
    return CampaignName(game, ActiveDigit(game));
}
// The campaign save the game is playing on right now: in practice mode the practice copy it opened last.
std::string PlayingName(int game) {
    return runtime_checkpoint_practice() && practice_digit >= 0 ? CampaignName(game, practice_digit)
                                                                 : ActiveName(game);
}
// "<stamp>" for folders kept aside (kept-<stamp>, deleted/...-<stamp>).
std::string Stamp() {
    std::time_t t = std::time(nullptr);
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&t));
    return stamp;
}
// `what` moved to <game backups>/deleted/<name>-<stamp> (never removed): a folder nothing uses any more that may
// still be the only copy of something. False when it could not be moved.
bool MoveToDeleted(int game, const fs::path& what, const std::string& name) {
    std::error_code ec;
    const fs::path to = GameBackups(game) / "deleted" / (name + "-" + Stamp());
    fs::create_directories(to.parent_path(), ec);
    fs::path target = to;
    for (int n = 2; fs::exists(target, ec); ++n) {
        target = to.parent_path() / (Utf8(to.filename()) + "-" + std::to_string(n));
    }
    fs::rename(what, target, ec);
    std::printf("Saves: %s %s\n", Utf8(what).c_str(),
                ec ? ("could not be moved aside: " + ec.message()).c_str() : ("moved to " + Utf8(target)).c_str());
    return !ec;
}
// The story save of a playthrough: "story" for the first (as before several playthroughs), "story-<n>" else.
std::string StoryFolder(int digit) {
    return digit <= 0 ? std::string("story") : "story-" + std::to_string(digit);
}
std::string SlotFolder(int game, int index) {
    return index == BbSaves::UndoSlot    ? std::string("before-load")
           : index == BbSaves::StorySlot ? StoryFolder(ActiveDigit(game))
                                         : "slot" + std::to_string(index + 1);
}
fs::path SlotDir(int game, int index) {
    return GameBackups(game) / SlotFolder(game, index);
}
// The request for the next start (a Load, Keep this progress): one per game, so a request for one game of the
// collection never replaces another's. pending-load.txt: the one file of older builds (read when it names this game).
fs::path PendingFile(int game) {
    return GameBackups(game).parent_path() / ("pending-load-u" + std::to_string(game) + ".txt");
}
fs::path LegacyPendingFile(int game) {
    return GameBackups(game).parent_path() / "pending-load.txt";
}
fs::path StoryState(int game, int digit) {
    return GameBackups(game) / (digit <= 0 ? std::string("story-state.txt")
                                           : "story-state-" + std::to_string(digit) + ".txt");
}
fs::path StoryState(int game) {
    return StoryState(game, ActiveDigit(game));
}

BbSaves::Checkpoint Lookup(int game, uint32_t task) {
    BbSaves::Checkpoint c;
    c.task = task;
    int row = 0;
    for (const TaskRow& t : tasks) {
        if (t.game != game) {
            continue;
        }
        if (t.task == task) {
            c.known = true;
            c.row = row;
            c.number = t.number;
            c.chapter = t.chapter;
            c.chapter_title = t.chapter_title;
            c.name = t.name;
            break;
        }
        ++row;
    }
    return c;
}

// The checkpoint a campaign save is at: the one decrypted 8-byte block that holds the task id.
BbSaves::Checkpoint ReadCheckpoint(int game, const fs::path& slot) {
    std::string bytes;
    if (!ReadShared(slot / "USR-DATA", bytes, header_size + task_offset, 8) || bytes.size() != 8) {
        return {};
    }
    unsigned char block[8];
    std::memcpy(block, bytes.data(), sizeof(block));
    BF_KEY key;
    BF_set_key(&key, sizeof(blowfish_key), blowfish_key);
    // Blowfish works on big-endian words, the save stores little-endian ones: each word byte-swapped going in,
    // and the decrypted little-endian word read back as big-endian.
    unsigned char in[8], out[8];
    for (int i = 0; i < 8; ++i) {
        in[i] = block[(i & ~3) + 3 - (i & 3)];
    }
    BF_ecb_encrypt(in, out, &key, BF_DECRYPT);
    const uint32_t task = uint32_t(out[0]) << 24 | uint32_t(out[1]) << 16 | uint32_t(out[2]) << 8 | out[3];
    return Lookup(game, task);
}

// Playing on from `from` reaches `to`: a later checkpoint of the same chapter, or the next chapter when `from`
// was among the last checkpoints of its chapter.
bool PlaysOn(int game, const BbSaves::Checkpoint& from, const BbSaves::Checkpoint& to) {
    if (!from.known || !to.known || to.row <= from.row) {
        return false;
    }
    if (to.chapter == from.chapter) {
        return true;
    }
    if (to.chapter != from.chapter + 1) {
        return false;
    }
    int left = 0, row = 0;
    for (const TaskRow& t : tasks) {
        if (t.game != game) {
            continue;
        }
        if (row++ > from.row && t.chapter == from.chapter && t.number) {
            ++left;
        }
    }
    return left <= chapter_end_checkpoints;
}

// The game's own progress text (param.bin's subtitle, 128 bytes at 128).
std::string ReadProgress(const fs::path& meta) {
    std::string text;
    if (!ReadShared(meta / "param.bin", text, 128, 128) || text.size() != 128) {
        return {};
    }
    return text.substr(0, text.find('\0'));
}

std::string Now() {
    std::time_t t = std::time(nullptr);
    char text[64];
    std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M", std::localtime(&t));
    return text;
}
// A file's time as Now() writes it ("2026-11-12 00:15"); empty when it is not there.
std::string FileDate(const fs::path& file) {
    std::error_code ec;
    const auto written = fs::last_write_time(file, ec);
    if (ec) {
        return {};
    }
    const auto sys = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        written - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
    const std::time_t t = std::chrono::system_clock::to_time_t(sys);
    char text[64];
    std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M", std::localtime(&t));
    return text;
}
// The Undo copies (defined with the game's save lists, further down): 0 the newest.
fs::path OverwriteDir(int game, int index = 0);
std::string UndoName(int game, int index = 0);
bool SwapUndo(int game, const std::string& name, std::string& error, int index = 0);

// `to` replaced by a copy of the two folders of a save (the save and its .sce_sys) found in `from`: copied next
// to it first, so a failed copy leaves `to` as it was.
bool CopySave(const fs::path& from, const fs::path& to, const std::string& name, std::string& error,
              const std::string& to_name = {}) {
    std::error_code ec;
    const fs::path temp = to.parent_path() / (Utf8(to.filename()) + ".new");
    fs::remove_all(temp, ec);
    fs::create_directories(temp, ec);
    const std::string out = to_name.empty() ? name : to_name;  // the copy's name (a playthrough into a slot)
    for (const std::string& suffix : {std::string(), std::string(".sce_sys")}) {
        fs::copy(from / (name + suffix), temp / (out + suffix), fs::copy_options::recursive, ec);
        if (ec) {
            error = ec.message();
            fs::remove_all(temp, ec);
            return false;
        }
    }
    if (!FlushTree(temp)) {
        error = "the copy could not be flushed to the disk";
        fs::remove_all(temp, ec);
        return false;
    }
    const fs::path old = to.parent_path() / (Utf8(to.filename()) + ".old");
    fs::remove_all(old, ec);
    if (fs::exists(to)) {
        fs::rename(to, old, ec);
        if (ec) {
            error = ec.message();
            fs::remove_all(temp, ec);
            return false;
        }
    }
    fs::rename(temp, to, ec);
    if (ec) {
        error = ec.message();
        std::error_code ignore;
        fs::rename(old, to, ignore);
        return false;
    }
    fs::remove_all(old, ec);
    return true;
}

// story-state.txt: "<task id of the story save> following|away"
struct StoryStatus {
    bool exists = false;
    bool following = true;
};
StoryStatus ReadStory(int game) {
    StoryStatus s;
    std::ifstream f(StoryState(game));
    std::string task, mode;
    if (f >> task >> mode) {
        s.exists = std::filesystem::exists(SlotDir(game, BbSaves::StorySlot) / SlotName(game) / "USR-DATA");
        s.following = mode != "away";
    }
    return s;
}
void WriteStory(int game, uint32_t task, bool following) {
    std::error_code ec;
    fs::create_directories(GameBackups(game), ec);
    char id[16];
    std::snprintf(id, sizeof(id), "%08x", task);
    WriteSmall(StoryState(game), std::string(id) + " " + (following ? "following" : "away") + "\n");
}

// The campaign save the game plays on (or, from `from`, another folder holding it: the practice copy) copied into a
// slot folder under the slot's name, with the time.
bool CopyCampaign(int game, int index, std::string& error, const fs::path& from = {}) {
    const fs::path to = SlotDir(game, index);
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    if (!CopySave(from.empty() ? SavesDir() : from, to, ActiveName(game), error, SlotName(game))) {
        return false;
    }
    WriteSmall(to / "saved.txt", Now() + "\n");
    return true;
}

} // namespace

namespace BbSaves {

int Game() {
    static const int game = [] {
        const char* exe = std::getenv("BB_EXE");
        if (!exe) {
            return 0;
        }
        if (std::strstr(exe, "big3")) {
            return 3;
        }
        if (std::strstr(exe, "big2")) {
            return 2;
        }
        return std::strcmp(exe, "eboot.bin") == 0 ? 1 : 0;
    }();
    return game;
}

Checkpoint Current() {
    std::lock_guard guard(lock);
    const auto now = std::chrono::steady_clock::now();
    if (Game() && now - current_checked > std::chrono::seconds(1)) {
        current_checked = now;
        std::error_code ec;
        // In practice mode the game saves to the practice copy: "Now" follows it.
        const fs::path file = (runtime_checkpoint_practice() ? GameBackups(Game()) / "practice" : SavesDir()) /
                              PlayingName(Game()) / "USR-DATA";
        const auto time = fs::last_write_time(file, ec);
        if (!ec && time != current_time && !runtime_savedata_mounted()) {
            current_time = time;
            current = ReadCheckpoint(Game(), file.parent_path());
        }
    }
    return current;
}

std::vector<GameSave> Games() {
    std::lock_guard guard(lock);
    std::vector<GameSave> games;
    const int game = Game();
    if (!game) {
        return games;
    }
    const fs::path saves = SavesDir();
    std::error_code ec;
    for (int d = 0; d <= 9; ++d) {
        const std::string name = CampaignName(game, d);
        if (!fs::exists(saves / name / "USR-DATA", ec)) {
            continue;
        }
        GameSave g;
        g.digit = d;
        g.playing = d == ActiveDigit(game);
        g.checkpoint = ReadCheckpoint(game, saves / name);
        g.date = FileDate(saves / (name + ".sce_sys") / "param.bin");
        games.push_back(g);
    }
    return games;
}

bool ReadSaves(std::vector<GameSave>& games, GameSave& undo, bool& has_undo) {
    // The overlay's present thread: `lock` is held through save copies (a Keep, an Undo), which it must not wait for.
    std::unique_lock guard(lock, std::try_to_lock);
    if (!guard.owns_lock()) {
        return false;
    }
    games = Games();
    has_undo = UndoSave(undo);
    return true;
}

std::vector<unsigned char> Picture(int digit, bool undo) {
    std::unique_lock guard(lock, std::try_to_lock);
    const int game = Game();
    if (!guard.owns_lock() || !game) {
        return {};
    }
    fs::path meta;
    if (undo) {
        const std::string name = UndoName(game);
        if (name.empty()) {
            return {};
        }
        meta = OverwriteDir(game) / (name + ".sce_sys");
    } else {
        meta = SavesDir() / (CampaignName(game, digit) + ".sce_sys");
    }
    for (const char* file : {"thumb.png", "icon0.png"}) {
        std::string bytes;
        if (ReadShared(meta / file, bytes) && !bytes.empty()) {
            return std::vector<unsigned char>(bytes.begin(), bytes.end());
        }
    }
    return {};
}

bool UndoSave(GameSave& out) {
    std::lock_guard guard(lock);
    const int game = Game();
    const std::string name = game ? UndoName(game) : std::string();
    if (name.empty()) {
        return false;
    }
    out = {};
    out.digit = CampaignDigit(game, name);
    out.checkpoint = ReadCheckpoint(game, OverwriteDir(game) / name);
    out.date = FirstLine(OverwriteDir(game) / "saved.txt");
    return true;
}

namespace {
// A request for the next start (pending-load.txt), then the restart. False (with `message`) when it could not be.
bool RequestAndRestart(int game, const std::string& request, std::string& message) {
    if (runtime_checkpoint_practice()) {   // (the page offers no Load then; a restart would drop the practice session)
        message = T("Practice mode: load or delete your games once the game has restarted.");
        return false;
    }
    if (runtime_savedata_mounted()) {
        message = T("The game is saving: try again in a moment.");
        return false;
    }
    if (!WriteSmall(PendingFile(game), "u" + std::to_string(game) + " " + request + "\n")) {
        message = T("Could not write the load request.");
        return false;
    }
    std::printf("Saves: %s requested, restarting\n", request.c_str());
    std::fflush(stdout);
    runtime_restart();
    return true;
}
} // namespace

bool LoadGame(int digit, std::string& message) {
    std::lock_guard guard(lock);
    const int game = Game();
    std::error_code ec;
    if (!game || digit < 0 || digit > 9 || !fs::exists(SavesDir() / CampaignName(game, digit) / "USR-DATA", ec)) {
        message = T("That game is not there any more.");
        return false;
    }
    return RequestAndRestart(game, "continue " + CampaignName(game, digit), message);
}

bool DeleteGame(int digit, std::string& message) {
    std::lock_guard guard(lock);
    const int game = Game();
    if (!game || digit < 0 || digit > 9 || digit == ActiveDigit(game) || runtime_checkpoint_practice()) {
        message = T("The game you are playing is not deleted.");
        return false;
    }
    if (runtime_savedata_trash_save(CampaignName(game, digit).c_str()) != 0) {
        message = T("Could not delete it.");
        return false;
    }
    message = fmt::format(fmt::runtime(T("Game {} deleted (moved to savedata-deleted).")), digit + 1);
    return true;
}

bool LoadUndo(std::string& message) {
    std::lock_guard guard(lock);
    const int game = Game();
    if (!game || UndoName(game).empty()) {
        message = T("There is nothing to undo.");
        return false;
    }
    return RequestAndRestart(game, "undo", message);
}

bool DeleteUndo(std::string& message) {
    if (!bbport_saves_trash_undo(0)) {
        message = T("Could not delete it.");
        return false;
    }
    message = T("The Undo copy is deleted (moved to the deleted folder).");
    return true;
}

// Entries the game's task list marks playable that are no place to start from: Naughty Dog's test entries
// (U1 ricks-test-1/2, U2 playtest, destructible-test-1, treasure-test-1), a bookkeeping step (U3
// ldn-buddy-remove-combat-skills, between London and the Chateau) and the demo kiosks' entries (U2 and U3
// #1 kiosk-trailer, U2 #70 kiosk-warzone-load-screen: the kiosk trailer is a movie the retail game doesn't
// ship, and a jump there stopped the game at its assert "m_currentMovieInfo.m_movieSize > 0"). Left out of
// the Checkpoints page and the launcher's (tools/export_options.py), and BB_START_CHECKPOINT refuses them;
// their numbers stay, so the list keeps the game's numbering.
static bool HiddenTask(int game, uint32_t task) {
    static const struct { int game; uint32_t task; } hidden[] = {
        {1, 0x626acf3c}, {1, 0x6f29e9e5},
        {2, 0x5d5e2861}, {2, 0xcdfaf8f7}, {2, 0x74d7c0f9}, {2, 0x621ec08b}, {2, 0x3cde7852},
        {3, 0x490efeff}, {3, 0x621ec08b},
    };
    for (const auto& h : hidden) {
        if (h.game == game && h.task == task) {
            return true;
        }
    }
    return false;
}

std::vector<Checkpoint> Checkpoints() {
    std::vector<Checkpoint> list;
    for (const TaskRow& t : tasks) {
        if (t.game == Game() && t.number && !HiddenTask(t.game, t.task)) {
            list.push_back(Lookup(t.game, t.task));
        }
    }
    return list;
}

bool JumpsAvailable() {
    return runtime_checkpoint_available() != 0;
}

bool Practising() {
    return runtime_checkpoint_practice() != 0;
}

bool StartPractice(std::string& message) {
    std::lock_guard guard(lock);
    const int game = Game();
    if (!game) {
        message = T("Practice mode is only for Uncharted 1, 2 and 3.");
        return false;
    }
    if (!Practising()) {
        if (runtime_savedata_mounted()) {
            message = T("The game is saving: try again in a moment.");
            return false;
        }
        // The practice copies start as the game's campaign saves; from now until the game restarts the game saves
        // there. Every campaign save (SAVEDATA0<game>0 to 9, runtime_savedata.c practice_redirect), not only the
        // first: the game also plays on a second one (0.3.6.52's Chapter Select made SAVEDATA0<game>1, and Continue
        // picks the newest), and the jumps were written into that one, the player's own save.
        std::error_code ec;
        const fs::path practice = GameBackups(game) / "practice";
        const fs::path temp = practice.parent_path() / "practice.new";
        fs::remove_all(temp, ec);
        fs::create_directories(temp, ec);
        std::string error = ec ? ec.message() : "";
        for (int n = 0; n <= 9 && error.empty(); ++n) {
            const std::string name = "SAVEDATA0" + std::to_string(game) + std::to_string(n);
            if (!fs::exists(SavesDir() / name / "USR-DATA", ec)) {
                continue;
            }
            for (const std::string& dir : {name, name + ".sce_sys"}) {
                if (fs::exists(SavesDir() / dir, ec)) {
                    fs::copy(SavesDir() / dir, temp / dir, fs::copy_options::recursive, ec);
                    if (ec) {
                        error = ec.message();
                        break;
                    }
                }
            }
        }
        if (error.empty()) {
            // An old session's practice copies go (none must come back for a save that is gone), unless the game
            // saved into one of them: that progress (offered by Keep this progress until now) moves to
            // kept-<time>, where it stays.
            if (fs::exists(practice, ec)) {
                bool played = false;
                for (int n = 0; n <= 9 && !played; ++n) {
                    const std::string name = CampaignName(game, n);
                    std::string mine, theirs;
                    if (!ReadShared(practice / name / "USR-DATA", mine)) {
                        continue;
                    }
                    played = !ReadShared(SavesDir() / name / "USR-DATA", theirs) || mine != theirs;
                }
                if (played) {
                    const fs::path aside = GameBackups(game) / ("kept-" + Stamp());
                    fs::rename(practice, aside, ec);
                    std::printf("Checkpoints: the last practice session's saves %s\n",
                                ec ? ("could not be kept: " + ec.message()).c_str()
                                   : ("are kept in " + Utf8(aside)).c_str());
                    if (ec) {
                        error = ec.message();
                    }
                } else {
                    fs::remove_all(practice, ec);
                }
            }
            if (error.empty()) {
                fs::rename(temp, practice, ec);
                if (ec) {
                    error = ec.message();
                }
            }
        }
        if (!error.empty()) {
            fs::remove_all(temp, ec);
            message = fmt::format(fmt::runtime(T("Could not start practice mode: {}")), error);
            return false;
        }
        fs::create_directories(practice, ec);
        runtime_checkpoint_set_practice(1);
        std::printf("Checkpoints: practice mode on (campaign saves go to %s)\n", Utf8(practice).c_str());
    }
    return true;
}

bool Jump(const Checkpoint& target, std::string& message) {
    std::lock_guard guard(lock);
    if (!Game() || !target.known || !JumpsAvailable()) {
        message = T("Checkpoint jumps are not available for this release of the game.");
        return false;
    }
    if (!StartPractice(message)) {
        return false;
    }
    runtime_checkpoint_request(target.task);
    message = fmt::format(fmt::runtime(T("Going to {}...")), Describe(target));
    return true;
}

bool KeepPractice(std::string& message) {
    std::lock_guard guard(lock);
    const int game = Game();
    std::error_code ec;
    if (!game || !Practising() ||
        !fs::exists(GameBackups(game) / "practice" / PlayingName(game) / "USR-DATA", ec)) {
        message = T("Nothing to keep yet: the game has not saved since the jump.");
        return false;
    }
    if (runtime_savedata_mounted()) {
        message = T("The game is saving: try again in a moment.");
        return false;
    }
    // The practice save becomes a new game of its own (the next free campaign save); the player's games stay as they
    // are. The restart copies it there before the game opens its saves (bbport_saves_apply_pending) and makes it
    // the game in play, so Continue starts there.
    int free_digit = -1;
    for (int d = 0; d <= 9 && free_digit < 0; ++d) {
        const std::string name = CampaignName(game, d);
        if (!fs::exists(SavesDir() / name, ec) && !fs::exists(SavesDir() / (name + ".sce_sys"), ec)) {
            free_digit = d;
        }
    }
    if (free_digit < 0) {
        message = T("There is no room for another game: delete one in the game's save list first.");
        return false;
    }
    if (!WriteSmall(PendingFile(game), "u" + std::to_string(game) + " practice-new " + PlayingName(game) + " " +
                                           CampaignName(game, free_digit) + "\n")) {
        message = T("Could not write the request.");
        return false;
    }
    std::printf("Checkpoints: keeping the practice save, restarting\n");
    std::fflush(stdout);
    runtime_restart();
    return true;
}

namespace {
// (lock held) The next free game's name, the reason New save cannot be made ("" none).
std::string NewSaveCheck(int game, int digit, std::string& to_name) {
    std::error_code ec;
    if (!game) {
        return T("Nothing to save yet: the game has not saved.");
    }
    if (Practising()) {
        return T("Not in practice mode: the game is saving to a practice copy. Keep this progress on the Checkpoints page makes a game of it.");
    }
    if (!fs::exists(SavesDir() / ActiveName(game) / "USR-DATA", ec)) {
        return T("Nothing to save yet: the game has not saved.");
    }
    if (runtime_savedata_mounted()) {
        return T("The game is saving: try again in a moment.");
    }
    for (int d = digit >= 0 ? digit : 0; d <= (digit >= 0 ? digit : 9); ++d) {
        const std::string name = CampaignName(game, d);
        if (!fs::exists(SavesDir() / name, ec) && !fs::exists(SavesDir() / (name + ".sce_sys"), ec)) {
            to_name = name;
            return {};
        }
    }
    return T("There is no room for another game: delete one in the game's save list first.");
}
} // namespace

std::string NewSaveProblem(int digit) {
    std::unique_lock guard(lock, std::try_to_lock);
    if (!guard.owns_lock()) {
        return T("The game is saving: try again in a moment.");
    }
    std::string to_name;
    return NewSaveCheck(Game(), digit, to_name);
}

bool NewSave(std::string& message, int wanted) {
    std::lock_guard guard(lock);
    const int game = Game();
    std::string to_name;
    message = NewSaveCheck(game, wanted, to_name);
    if (!message.empty()) {
        return false;
    }
    // Both folders (the save and its .sce_sys) copied beside their place first (.bbnew), then renamed into it: a
    // copy that fails leaves nothing behind.
    const std::string from_name = ActiveName(game);
    const fs::path saves = SavesDir();
    std::error_code ec;
    bool ok = true;
    for (const std::string suffix : {std::string(), std::string(".sce_sys")}) {
        fs::remove_all(saves / (to_name + suffix + ".bbnew"), ec);
        ec.clear();
        if (fs::exists(saves / (from_name + suffix), ec)) {
            fs::copy(saves / (from_name + suffix), saves / (to_name + suffix + ".bbnew"), fs::copy_options::recursive, ec);
            ok = ok && !ec && FlushTree(saves / (to_name + suffix + ".bbnew"));
        }
    }
    for (const std::string suffix : {std::string(".sce_sys"), std::string()}) {
        if (ok && fs::exists(saves / (to_name + suffix + ".bbnew"), ec)) {
            fs::rename(saves / (to_name + suffix + ".bbnew"), saves / (to_name + suffix), ec);
            ok = ok && !ec;
        }
    }
    if (!ok) {
        const std::string why = ec.message();
        for (const std::string suffix : {std::string(), std::string(".sce_sys")}) {
            fs::remove_all(saves / (to_name + suffix + ".bbnew"), ec);
            fs::remove_all(saves / (to_name + suffix), ec);
        }
        std::printf("Saves: New save: %s could not be copied to %s (%s)\n", from_name.c_str(), to_name.c_str(), why.c_str());
        message = T("Could not write the request.");
        return false;
    }
    const int digit = CampaignDigit(game, to_name);
    std::printf("Saves: New save: %s copied as %s (game %d)\n", from_name.c_str(), to_name.c_str(), digit + 1);
    std::fflush(stdout);
    message = fmt::format(fmt::runtime(T("Saved as game {}.")), digit + 1);
    return true;
}

int JumpResult() {
    return runtime_checkpoint_result();
}

std::string Describe(const Checkpoint& c, bool translated) {
    const auto tr = [translated](const char* english) { return translated ? T(english) : english; };
    if (!c.known) {
        return c.task ? tr("an unknown checkpoint") : tr("no save yet");
    }
    std::string text =
        c.number ? fmt::format(fmt::runtime(tr("Checkpoint {}")), c.number) : std::string(tr("Cutscene"));
    if (!c.name.empty()) {
        text += " \xC2\xB7 " + c.name;
    }
    return text + " \xC2\xB7 " + fmt::format(fmt::runtime(tr("Chapter {}")), c.chapter) + " " + c.chapter_title;
}

} // namespace BbSaves

namespace {

bool PutBack(int game, const std::string& folder);

// A slot chosen with Load put back as the campaign save.
void ApplyPending(int game) {
    std::error_code ec;
    fs::path pending = PendingFile(game);
    if (!fs::exists(pending, ec)) {
        pending = LegacyPendingFile(game);
    } else if (fs::exists(LegacyPendingFile(game), ec) &&
               FirstLine(LegacyPendingFile(game)).rfind("u" + std::to_string(game) + " ", 0) == 0) {
        fs::remove(LegacyPendingFile(game), ec);   // (an older request for this game: the newer file's goes first)
    }
    std::istringstream f(FirstLine(pending));
    std::string which_game, folder, from_name, to_name;
    if (!(f >> which_game >> folder)) {
        return;
    }
    if (folder == "practice-new") {
        f >> from_name >> to_name;
    } else if (folder == "continue") {
        f >> to_name;
    }
    if (which_game != "u" + std::to_string(game)) {
        return;  // a request for another game of the collection: it applies when that game starts
    }
    fs::remove(pending, ec);
    if (fs::exists(pending, ec)) {
        // Could not be removed (antivirus, a synced or read-only folder): applied now it would be applied again at
        // every start, each time throwing away that session's progress.
        std::printf("Save slots: %s could not be removed: the load is not applied\n", Utf8(pending).c_str());
        return;
    }
    if (folder == "practice-new") {
        // Keep this progress: the practice save as a new game (copied, not moved, until the copy is complete).
        const int to_digit = CampaignDigit(game, to_name);
        const fs::path practice = GameBackups(game) / "practice";
        // Not made: the kept progress moves out of the practice folder (the next jump starts it afresh) to
        // kept-<time>, where it stays, and the log says where.
        const auto keep_aside = [&](const std::string& why) {
            const fs::path aside = GameBackups(game) / ("kept-" + Stamp());
            std::error_code move_ec;
            fs::rename(practice, aside, move_ec);
            std::printf("Saves: the practice save could NOT become a new game (%s -> %s: %s); it is kept in %s\n",
                        from_name.c_str(), to_name.c_str(), why.c_str(),
                        move_ec ? Utf8(practice).c_str() : Utf8(aside).c_str());
        };
        if (to_digit < 0 || CampaignDigit(game, from_name) < 0 || !fs::exists(practice / from_name / "USR-DATA", ec)) {
            std::printf("Saves: Keep this progress: no practice save to keep (%s)\n", from_name.c_str());
            return;
        }
        if (fs::exists(SavesDir() / to_name, ec) || fs::exists(SavesDir() / (to_name + ".sce_sys"), ec)) {
            keep_aside(to_name + " is taken");
            return;
        }
        // Both folders copied beside their place (.bbkeep) and flushed, then renamed in (the .sce_sys first: a game
        // shows only with its save folder): a crash or a power cut leaves no half copy under the game's name, and the
        // practice copy stays until the new game is in place.
        std::string error;
        const fs::path saves = SavesDir();
        for (const std::string suffix : {std::string(), std::string(".sce_sys")}) {
            std::error_code copy_ec;
            fs::remove_all(saves / (to_name + suffix + ".bbkeep"), copy_ec);
            copy_ec.clear();
            fs::copy(practice / (from_name + suffix), saves / (to_name + suffix + ".bbkeep"), fs::copy_options::recursive,
                     copy_ec);
            if (!copy_ec && !FlushTree(saves / (to_name + suffix + ".bbkeep"))) {
                copy_ec = std::make_error_code(std::errc::io_error);
            }
            if (copy_ec && error.empty()) {
                error = copy_ec.message();
            }
        }
        for (const std::string suffix : {std::string(".sce_sys"), std::string()}) {
            std::error_code rename_ec;
            if (error.empty()) {
                fs::rename(saves / (to_name + suffix + ".bbkeep"), saves / (to_name + suffix), rename_ec);
                if (rename_ec) {
                    error = rename_ec.message();
                }
            }
        }
        if (!error.empty()) {
            // Both names were checked free above: only this copy is removed.
            std::error_code ignore;
            for (const std::string suffix : {std::string(), std::string(".sce_sys")}) {
                fs::remove_all(saves / (to_name + suffix + ".bbkeep"), ignore);
                fs::remove_all(saves / (to_name + suffix), ignore);
            }
            keep_aside(error);
            return;
        }
        // A new game: the game's icon until it is first saved by hand (the practice save's picture is of the jump).
        fs::remove(saves / (to_name + ".sce_sys") / "thumb.png", ec);
        SetActiveDigit(game, to_digit);
        // Only the kept save leaves the practice folder: another one the game played on there is kept by the next
        // practice start (kept-<time>), not thrown away.
        fs::remove_all(practice / from_name, ec);
        fs::remove_all(practice / (from_name + ".sce_sys"), ec);
        std::printf("Saves: the practice save is now game %d (%s); the other games are as they were\n", to_digit + 1,
                    to_name.c_str());
        return;
    }
    if (folder == "continue" || folder == "undo") {
        // The Saves page's Load: that game (or the Undo copy, swapped in first) made the newest, which Continue
        // starts, and the game in play.
        std::string name = to_name, error;
        if (folder == "undo") {
            name = UndoName(game);
            if (name.empty() || !SwapUndo(game, name, error)) {
                std::printf("Saves: Undo could NOT be put back (%s): the saves stay as they were\n",
                            name.empty() ? "nothing kept" : error.c_str());
                return;
            }
            std::printf("Saves: %s put back as it was (the save it replaced is the next Undo)\n", name.c_str());
        }
        const int digit = CampaignDigit(game, name);
        const fs::path param = SavesDir() / (name + ".sce_sys") / "param.bin";
        if (digit < 0 || !fs::exists(param, ec)) {
            std::printf("Saves: %s is not there: Continue starts where it would\n", name.c_str());
            return;
        }
        // Made the newest for the game's save search; its own time comes back once the game has read it
        // (bbport_saves_mounted), so its "saved" date stays the real one.
        {
            std::lock_guard guard(lock);
            continue_time = fs::last_write_time(param, ec);
            continue_name = ec ? std::string() : name;
        }
        fs::last_write_time(param, fs::file_time_type::clock::now(), ec);
        SetActiveDigit(game, digit);
        std::printf("Saves: Continue starts %s%s\n", name.c_str(), ec ? " (its time could not be set)" : "");
        return;
    }
    PutBack(game, folder);
}

// A slot folder (slot1..5, before-load, story) put back as the campaign save at start-up (a Load from the overlay's
// Saves page), while the game has no save open. False when it was not (the player's save is then as it was).
bool PutBack(int game, const std::string& folder) {
    std::error_code ec;
    if (folder.find_first_of("/\\.") != std::string::npos) {
        return false;
    }
    if (folder == "practice") {
        // An older build's Keep this progress (it put the practice save over the game in play): Keep makes a new
        // game now (practice-new), so this one is not applied.
        std::printf("Save slots: an older Keep this progress request is not applied\n");
        return false;
    }
    const fs::path from = GameBackups(game) / folder;
    // Into the playthrough the game plays on; a slot folder holds its save under the slot's name.
    const std::string name = ActiveName(game);
    const std::string src = SlotName(game);
    const fs::path saves = SavesDir();
    std::string error;
    // Both folders copied beside the campaign save first (.bbload). Then the swap: the player's folders moved aside
    // (.bbold), the copies renamed into place, and only then the old folders removed. A failure at any step puts
    // the player's folders back as they were and removes every temporary folder.
    const std::string dirs[] = {name, name + ".sce_sys"};
    const std::string src_dirs[] = {src, src + ".sce_sys"};
    const auto temp_of = [&](const std::string& dir, const char* suffix) { return saves / (dir + suffix); };
    bool ok = true;
    for (const std::string& dir : dirs) {
        fs::remove_all(temp_of(dir, ".bbload"), ec);
        // (the start-up check, RecoverAside, has put back or moved aside any earlier .bbold: one still here is
        // someone's save, never removed)
        if (fs::exists(temp_of(dir, ".bbold"), ec) && !MoveToDeleted(game, temp_of(dir, ".bbold"), dir + ".bbold")) {
            error = "an earlier " + dir + ".bbold could not be moved aside";
            ok = false;
        }
    }
    for (int i = 0; ok && i < 2; ++i) {
        fs::copy(from / src_dirs[i], temp_of(dirs[i], ".bbload"), fs::copy_options::recursive, ec);
        if (!ec && !FlushTree(temp_of(dirs[i], ".bbload"))) {
            ec = std::make_error_code(std::errc::io_error);
        }
        if (ec) {
            error = ec.message();
            ok = false;
            break;
        }
    }
    bool moved_aside[2] = {false, false}, moved_in[2] = {false, false};
    for (int i = 0; ok && i < 2; ++i) {
        if (fs::exists(saves / dirs[i], ec)) {
            fs::rename(saves / dirs[i], temp_of(dirs[i], ".bbold"), ec);
            if (ec) {
                error = ec.message();
                ok = false;
                break;
            }
            moved_aside[i] = true;
        }
    }
    for (int i = 0; ok && i < 2; ++i) {
        fs::rename(temp_of(dirs[i], ".bbload"), saves / dirs[i], ec);
        if (ec) {
            error = ec.message();
            ok = false;
            break;
        }
        moved_in[i] = true;
    }
    std::error_code ignore;
    if (!ok) {
        for (int i = 0; i < 2; ++i) {
            if (moved_in[i]) {
                fs::remove_all(saves / dirs[i], ignore);
            }
            if (moved_aside[i]) {
                fs::rename(temp_of(dirs[i], ".bbold"), saves / dirs[i], ignore);
            }
        }
    }
    // Loading "Before the last load" swaps: the save it replaced becomes the new before-load copy (undo and redo,
    // as the confirmation says), instead of being thrown away. A step that fails leaves .bbold in place.
    bool keep_old = false;
    if (ok && folder == SlotFolder(game, BbSaves::UndoSlot)) {
        bool swapped = true;
        for (int i = 0; i < 2; ++i) {
            const std::string& dir = dirs[i];        // in the saves folder
            const std::string& kept = src_dirs[i];   // in the before-load folder
            if (!fs::exists(temp_of(dir, ".bbold"), ignore)) {
                continue;
            }
            fs::remove_all(from / (kept + ".bbswap"), ignore);
            std::error_code e1, e2;
            if (fs::exists(from / kept, ignore)) {
                fs::rename(from / kept, from / (kept + ".bbswap"), e1);
            }
            if (!e1) {
                fs::rename(temp_of(dir, ".bbold"), from / kept, e2);
            }
            if (e1 || e2) {
                swapped = false;
                if (!e1 && fs::exists(from / (kept + ".bbswap"), ignore)) {
                    fs::rename(from / (kept + ".bbswap"), from / kept, ignore);
                }
                continue;
            }
            fs::remove_all(from / (kept + ".bbswap"), ignore);
        }
        if (swapped) {
            WriteSmall(from / "saved.txt", Now() + "\n");
        } else {
            keep_old = true;
            std::printf("Save slots: the replaced save could not become before-load; kept beside the save (.bbold)\n");
        }
    }
    for (const std::string& dir : dirs) {
        fs::remove_all(temp_of(dir, ".bbload"), ignore);
        if (ok && !keep_old) {
            fs::remove_all(temp_of(dir, ".bbold"), ignore);
        }
    }
    if (ok && folder == StoryFolder(ActiveDigit(game))) {
        WriteStory(game, ReadCheckpoint(game, saves / name).task, true);
    }
    std::printf("Save slots: %s %s\n", Utf8(from).c_str(),
                ok ? "restored as the campaign save" : ("NOT restored: " + error).c_str());
    return ok;
}

} // namespace

// runtime_checkpoint.c (BB_CHECKPOINT_TEST): practice mode on, with its copy, before a test jump.
static int StartPracticeImpl() {
    std::string message;
    const bool ok = BbSaves::StartPractice(message);
    if (!ok) {
        std::printf("Checkpoints: %s\n", message.c_str());
    }
    return ok;
}

namespace {
// Folders a swap or a copy left beside the saves when it was cut short (a crash, a kill, a power cut), put right at the
// start before anything else: a save set aside (.bbswap, .bbold) whose own name is missing goes back to it (it is the
// player's save); any other leftover (a copy on its way in: .bbnew, .bbload, .bbkeep; a set-aside save whose name is
// back) moves to the backups' deleted folder, never removed. Nothing is left that the game would list as a save or
// that would stop Undo.
void RecoverAside(int game, const fs::path& folder, std::initializer_list<const char*> asides,
                  std::initializer_list<const char*> copies) {
    std::error_code ec;
    std::vector<fs::path> found;
    for (const auto& entry : fs::directory_iterator(folder, ec)) {
        found.push_back(entry.path());
    }
    for (const fs::path& path : found) {
        const std::string name = Utf8(path.filename());
        for (const char* suffix : asides) {
            const size_t n = std::strlen(suffix);
            if (name.size() > n && name.compare(name.size() - n, n, suffix) == 0) {
                const fs::path own = folder / fs::u8path(name.substr(0, name.size() - n));
                if (!fs::exists(own, ec)) {
                    fs::rename(path, own, ec);
                    std::printf("Saves: %s %s\n", Utf8(path).c_str(),
                                ec ? ("could NOT be put back: " + ec.message()).c_str()
                                   : "was set aside by a step cut short: put back");
                } else {
                    MoveToDeleted(game, path, name);
                }
            }
        }
        for (const char* suffix : copies) {
            const size_t n = std::strlen(suffix);
            if (name.size() > n && name.compare(name.size() - n, n, suffix) == 0) {
                MoveToDeleted(game, path, name);
            }
        }
    }
}
} // namespace

// runtime_savedata.c, before the game's first save mount: a slot chosen with Load is put back now, and a player
// without a story save gets one from the campaign save as it is, before this session writes anything (a first
// save written from Chapter Select would otherwise start it in the wrong place).
static void ApplyPendingImpl() {
    const int game = BbSaves::Game();
    if (!game) {
        return;
    }
    std::lock_guard guard(lock);
    // Once per release folder, before anything here can change a save: every save of this release (the three
    // games' campaign and profile saves) copied to <saves>.backups/before-save-slots, so a player always has the
    // saves as they were before the save slots, story saves and checkpoint jumps first ran.
    {
        std::error_code ec;
        const fs::path saves = SavesDir();
        const fs::path first = saves.parent_path() / (Utf8(saves.filename()) + ".backups") / "before-save-slots";
        if (!fs::exists(first, ec) && fs::is_directory(saves, ec)) {
            const fs::path temp = first.parent_path() / "before-save-slots.new";
            fs::remove_all(temp, ec);
            fs::create_directories(temp, ec);
            bool ok = !ec;
            for (const auto& entry : fs::directory_iterator(saves, ec)) {
                std::error_code dir_ec;
                if (ok && entry.is_directory(dir_ec) && Utf8(entry.path().filename()).rfind("SAVEDATA", 0) == 0) {
                    fs::copy(entry.path(), temp / entry.path().filename(), fs::copy_options::recursive, ec);
                    ok = !ec;
                }
            }
            if (ok) {
                fs::rename(temp, first, ec);
                ok = !ec;
            }
            std::printf("Save slots: %s\n", ok ? ("every save backed up once to " + Utf8(first)).c_str()
                                                : ("the one-time save backup failed: " + ec.message()).c_str());
        }
    }
    ActiveDigit(game);  // the playthrough the game played on last (active.txt), before anything uses it
    {
        std::error_code ec;
        // (the saves: Load and Undo swaps, New save and Keep copies; before-load's swap; the slot folders' CopySave)
        RecoverAside(game, SavesDir(), {".bbswap", ".bbold"}, {".bbnew", ".bbload", ".bbkeep"});
        if (fs::is_directory(GameBackups(game) / "before-load", ec)) {
            RecoverAside(game, GameBackups(game) / "before-load", {".bbswap"}, {});
        }
        if (fs::is_directory(GameBackups(game), ec)) {
            RecoverAside(game, GameBackups(game), {".old"}, {".new"});
        }
    }
    ApplyPending(game);
    std::error_code ec;
    const fs::path campaign = SavesDir() / ActiveName(game);
    const char* story_env = std::getenv("BB_STORY_SAVES");
    if (story_env && story_env[0] == '1' && !ReadStory(game).exists && fs::exists(campaign / "USR-DATA", ec)) {
        const BbSaves::Checkpoint now = ReadCheckpoint(game, campaign);
        std::string error;
        if (now.known && CopyCampaign(game, BbSaves::StorySlot, error)) {
            WriteStory(game, now.task, true);
            std::printf("Story save: started at %s\n", BbSaves::Describe(now, false).c_str());
        }
    }
}

// bbport (device-loss build): the checkpoint in the campaign save the game closed last (the save file, not game
// memory: the same in every release), logged when it changes and named by a GPU crash report (BbSavesCrashWhere).
static std::mutex where_mutex;
static uint32_t where_task = 0;
static std::string where_text;
static void NoteCheckpointReached(const BbSaves::Checkpoint& c) {
    if (!c.task) {
        return;
    }
    std::lock_guard guard(where_mutex);
    if (c.task == where_task) {
        return;
    }
    where_task = c.task;
    where_text = BbSaves::Describe(c, false);
    std::printf("Checkpoint reached: task %08x %s\n", c.task, where_text.c_str());
}

// runtime_savedata.c, after the game closed a save: when it was the campaign save, the story save follows it if
// the new checkpoint plays on from the story save's, and stops following otherwise.
static void ClosedImpl(const char* host_dir) {
    const int game = BbSaves::Game();
    if (!game || !host_dir) {
        return;
    }
    const fs::path dir = fs::u8path(host_dir);
    // Only the player's own campaign saves (not the practice copies of checkpoint jumps): each playthrough's story
    // save follows its own.
    const int digit = CampaignDigit(game, Utf8(dir.filename()));
    if (digit >= 0) {
        NoteCheckpointReached(ReadCheckpoint(game, dir)); // (device-loss build; practice copies too)
    }
    if (digit < 0 || dir.parent_path() != SavesDir()) {
        return;
    }
    std::lock_guard guard(lock);
    SetActiveDigit(game, digit);
    // The game's lists keep it simple (as on the console: games, New save, Undo): no story saves.
    // BB_STORY_SAVES=1: the story save follows as before (the overlay's Saves page).
    static const bool story_saves = [] {
        const char* env = std::getenv("BB_STORY_SAVES");
        return env && env[0] == '1';
    }();
    if (!story_saves) {
        return;
    }
    const BbSaves::Checkpoint now = ReadCheckpoint(game, dir);
    if (!now.known) {
        return;
    }
    const StoryStatus story = ReadStory(game);
    std::string error;
    if (!story.exists) {
        if (CopyCampaign(game, BbSaves::StorySlot, error)) {
            WriteStory(game, now.task, true);
            std::printf("Story save: started at %s\n", BbSaves::Describe(now, false).c_str());
        }
        return;
    }
    if (!story.following) {
        return;
    }
    const BbSaves::Checkpoint was =
        ReadCheckpoint(game, SlotDir(game, BbSaves::StorySlot) / SlotName(game));
    if (now.task == was.task || PlaysOn(game, was, now)) {
        if (CopyCampaign(game, BbSaves::StorySlot, error)) {
            WriteStory(game, now.task, true);
        } else {
            std::printf("Story save: could not copy the campaign save (%s)\n", error.c_str());
        }
        return;
    }
    WriteStory(game, was.task, false);
    std::printf("Story save: kept at %s (the campaign save moved to %s)\n", BbSaves::Describe(was, false).c_str(),
                BbSaves::Describe(now, false).c_str());
}

// BB_TEST_JUMP_EVERY=<seconds> (tests only; off unless set): a soak across many areas and chapters. Every that
// many seconds of play the game jumps on BB_TEST_JUMP_STEP (default 5) checkpoints in its list, from the
// checkpoint it is at, with the overlay's jump (BbSaves::Jump: the first one turns practice mode on, so the
// player's own save is never written), and wraps at the end. Dev and test entries (Naughty Dog's test levels at
// the end of the U1 and U2 lists, kiosk demos, the end credits) are left out. Play time is the time between the
// game's frames (runtime_checkpoint.c calls this once a frame); a gap over half a second (a load) does not count.
// BB_TEST_JUMP_FIRST=<seconds>: the first jump after that many (default BB_TEST_JUMP_EVERY).
// Each jump logs "Test jump: #N name (chapter C title)" and starts a "VRAM load:" line (BB_VRAM_STATS).
namespace {
bool SoakSkipped(const BbSaves::Checkpoint& c) {
    const std::string& n = c.name;
    return n.empty() || n == "?" || n == "end" || n.find("kiosk") != std::string::npos;
}
bool DevTail(const BbSaves::Checkpoint& c) {
    for (const char* word : {"test", "mocap", "tech-dive", "unused", "empty-level"}) {
        if (c.name.find(word) != std::string::npos) {
            return true;
        }
    }
    return false;
}
std::vector<BbSaves::Checkpoint> SoakList() {
    std::vector<BbSaves::Checkpoint> list;
    for (const BbSaves::Checkpoint& c : BbSaves::Checkpoints()) {
        if (DevTail(c)) {
            break;  // everything after the first dev entry is Naughty Dog's (U1 ch22 "start" x3 too)
        }
        if (!SoakSkipped(c)) {
            list.push_back(c);
        }
    }
    return list;
}
} // namespace

static void TestJumpImpl() {
    static const double every = [] {
        const char* env = std::getenv("BB_TEST_JUMP_EVERY");
        return env && env[0] ? std::atof(env) : 0.0;
    }();
    if (every <= 0.0) {
        return;
    }
    static const int step = [] {
        const char* env = std::getenv("BB_TEST_JUMP_STEP");
        const int value = env && env[0] ? std::atoi(env) : 5;
        return value != 0 ? value : 5;
    }();
    static const double first = [] {
        const char* env = std::getenv("BB_TEST_JUMP_FIRST");
        return env && env[0] ? std::atof(env) : every;
    }();
    static std::vector<BbSaves::Checkpoint> list;
    static bool started = false, reported = false;
    static int index = -1, jumps = 0;
    static double played = 0.0, due = 0.0;
    static std::chrono::steady_clock::time_point last{};
    const auto now = std::chrono::steady_clock::now();
    if (!started) {
        started = true;
        last = now;
        due = first;
        list = SoakList();
        std::printf("Test jump: every %.0f s of play (first after %.0f s), %d checkpoints a step, %zu checkpoints "
                    "in the list (BB_TEST_JUMP_EVERY)\n",
                    every, first, step, list.size());
        std::fflush(stdout);
        return;
    }
    const double gap = std::chrono::duration<double>(now - last).count();
    last = now;
    if (gap < 0.5) {
        played += gap;
    }
    if (played < due || list.empty()) {
        return;
    }
    if (!BbSaves::JumpsAvailable()) {
        if (!reported) {
            reported = true;
            std::printf("Test jump: checkpoint jumps are not available for this release; no jumps\n");
        }
        due = played + every;
        return;
    }
    if (index < 0) {
        // From the checkpoint the game is at (its campaign save), or the start of the list.
        const BbSaves::Checkpoint now_at = BbSaves::Current();
        index = 0;
        for (size_t i = 0; i < list.size(); ++i) {
            if (now_at.known && list[i].task == now_at.task) {
                index = static_cast<int>(i);
                break;
            }
        }
        std::printf("Test jump: starting from %s\n", BbSaves::Describe(now_at, false).c_str());
    }
    const int count = static_cast<int>(list.size());
    index = ((index + step) % count + count) % count;
    const BbSaves::Checkpoint& target = list[index];
    std::string message;
    ++jumps;
    if (BbSaves::Jump(target, message)) {
        Vulkan::Vram::test_jump_seq.fetch_add(1, std::memory_order_relaxed);
        std::printf("Test jump: #%d %s (chapter %d %s) [jump %d at %.0f s of play]\n", target.number,
                    target.name.c_str(), target.chapter, target.chapter_title.c_str(), jumps, played);
    } else {
        std::printf("Test jump: #%d %s not made: %s\n", target.number, target.name.c_str(), message.c_str());
    }
    std::fflush(stdout);
    due = played + every;
}

// The game's threads call these (runtime_checkpoint.c, runtime_savedata.c). A C++ exception escaping into that C code
// ended the game with a fail-fast (0xC0000409) and no crash report; here it is logged, and the save in question is
// left as it was (every step above copies first and replaces last).
namespace {
template <typename F>
bool Guarded(const char* what, F&& body) {
    try {
        body();
        return true;
    } catch (const std::exception& e) {
        std::printf("Save slots: %s failed: %s (saves left as they were)\n", what, e.what());
    } catch (...) {
        std::printf("Save slots: %s failed (saves left as they were)\n", what);
    }
    std::fflush(stdout);
    return false;
}
} // namespace

extern "C" int bbport_saves_start_practice(void) {
    int ok = 0;
    Guarded("practice start", [&] { ok = StartPracticeImpl(); });
    return ok;
}

extern "C" void bbport_saves_test_jump_tick(void) {
    static const bool on = [] {
        const char* env = std::getenv("BB_TEST_JUMP_EVERY");
        return env && env[0] && std::atof(env) > 0.0;
    }();
    if (on) {
        Guarded("test jump", [] { TestJumpImpl(); });
    }
}

extern "C" void bbport_saves_apply_pending(void) {
    Guarded("start-up check", [] { ApplyPendingImpl(); });
}

extern "C" void bbport_saves_closed(const char* host_dir) {
    Guarded("story save update", [&] { ClosedImpl(host_dir); });
}

// bbport (device-loss build): where the player was, for the GPU crash report (vk_semaphore.cpp DeviceLost).
void BbSavesCrashWhere() {
    std::unique_lock guard(where_mutex, std::try_to_lock); // (never wait in a crash report)
    if (!guard.owns_lock() || !where_task) {
        std::printf("GPU crash: game at task unknown (%s)\n",
                    guard.owns_lock() ? "no checkpoint saved this run" : "busy");
        return;
    }
    std::printf("GPU crash: game at task %08x %s (the checkpoint the game saved last)\n", where_task,
                where_text.c_str());
}

// The game's own save list (runtime_services.c, sceSaveDataDialog load list): the slots join it, after the game's
// own saves. Slot indexes as in BbSaves (0..4 the slots, UndoSlot, StorySlot).
extern "C" int bbport_saves_game(void) {
    return BbSaves::Game();
}

namespace {
// The Undo copies: overwrite (the newest), overwrite-2, overwrite-3; a new one moves the others along and the oldest
// to the deleted folder. One copy, replaced at every overwrite, lost the player's progress to a second overwrite of
// the same game (Chapter Select twice) or of another one. List entries UndoOverwrite + index.
constexpr int UndoOverwrite = 200;
constexpr int UndoKept = 3;
fs::path OverwriteDir(int game, int index) {
    return GameBackups(game) / (index <= 0 ? std::string("overwrite") : "overwrite-" + std::to_string(index + 1));
}
std::string UndoName(int game, int index) {
    if (index < 0 || index >= UndoKept) {
        return {};
    }
    std::istringstream f(FirstLine(OverwriteDir(game, index) / "name.txt"));
    std::string name;
    std::error_code ec;
    if (!(f >> name) || CampaignDigit(game, name) < 0 ||
        !fs::exists(OverwriteDir(game, index) / name / "USR-DATA", ec)) {
        return {};
    }
    return name;
}
// The undo copy and the save of the same name trade places (the game has not opened it yet), both folders (the save
// and its .sce_sys) together: (1) the save's folders aside (.bbswap), (2) the kept folders into place, (3) the folders
// set aside become the next Undo. A failure in (1) or (2) puts every folder back where it was (false, `error`); one
// in (3) leaves the replaced save beside the saves as .bbswap, which nothing removes, and says so.
bool SwapUndo(int game, const std::string& name, std::string& error, int index) {
    const fs::path saves = SavesDir(), undo = OverwriteDir(game, index);
    const std::string dirs[] = {name, name + ".sce_sys"};
    const auto aside_of = [&](int i) { return saves / (dirs[i] + ".bbswap"); };
    std::error_code ec, ignore;
    for (int i = 0; i < 2; ++i) {
        if (fs::exists(aside_of(i), ignore)) {
            error = Utf8(aside_of(i).filename()) + " from an earlier Undo is still there";
            return false;
        }
        if (!fs::exists(undo / dirs[i], ignore)) {
            error = "the kept copy has no " + dirs[i];
            return false;
        }
    }
    bool aside[2] = {false, false}, placed[2] = {false, false};
    const auto roll_back = [&] {
        for (int i = 0; i < 2; ++i) {
            if (placed[i]) {
                fs::rename(saves / dirs[i], undo / dirs[i], ignore);
            }
            if (aside[i]) {
                fs::rename(aside_of(i), saves / dirs[i], ignore);
            }
        }
    };
    for (int i = 0; i < 2; ++i) {
        if (!fs::exists(saves / dirs[i], ignore)) {
            continue;
        }
        fs::rename(saves / dirs[i], aside_of(i), ec);
        if (ec) {
            error = ec.message();
            roll_back();
            return false;
        }
        aside[i] = true;
    }
    for (int i = 0; i < 2; ++i) {
        fs::rename(undo / dirs[i], saves / dirs[i], ec);
        if (ec) {
            error = ec.message();
            roll_back();
            return false;
        }
        placed[i] = true;
    }
    for (int i = 0; i < 2; ++i) {
        if (aside[i]) {
            fs::rename(aside_of(i), undo / dirs[i], ec);
            if (ec) {
                std::printf("Saves: the replaced %s could not become the next Undo (%s): kept as %s\n",
                            dirs[i].c_str(), ec.message().c_str(), Utf8(aside_of(i)).c_str());
            }
        }
    }
    WriteSmall(undo / "saved.txt", Now() + "\n");
    return true;
}
} // namespace

// The campaign save the game plays on (SAVEDATA0<game><n>), for the game's save lists and the save pictures: once
// known, without `lock` (held through save copies).
extern "C" void bbport_saves_active_name(char* out, size_t size) {
    {
        std::scoped_lock name_lock{active_name_mutex};
        if (!active_name.empty()) {
            std::snprintf(out, size, "%s", active_name.c_str());
            return;
        }
    }
    std::lock_guard guard(lock);
    const int game = BbSaves::Game();
    std::snprintf(out, size, "%s", game ? ActiveName(game).c_str() : "");
}

// The playthrough number (0-9) of a campaign save name, -1 for another save.
extern "C" int bbport_saves_campaign_digit(const char* dir) {
    const int game = BbSaves::Game();
    return game && dir ? CampaignDigit(game, dir) : -1;
}

// The Undo entry of the game's Load list (SAVE_UNDO in runtime_services.c): 1 when a game was kept before it was
// saved over; `label` gets its lines (name, the game's progress text, where, when it was kept) and `picture` its
// picture (empty when it has none).
extern "C" int bbport_saves_list_entry(int index, char* label, size_t label_size, char* picture, size_t picture_size) {
    int used = 0;
    Guarded("save list entry", [&] {
        std::lock_guard guard(lock);
        const int game = BbSaves::Game();
        const int kept = index - UndoOverwrite;
        const std::string inner = game && kept >= 0 && kept < UndoKept ? UndoName(game, kept) : std::string();
        if (inner.empty()) {
            return;
        }
        const fs::path dir = OverwriteDir(game, kept);
        std::string text = fmt::format(fmt::runtime(T("Undo - Game {} as it was before it was saved over")),
                                       CampaignDigit(game, inner) + 1);
        const std::string progress = ReadProgress(dir / (inner + ".sce_sys"));
        if (!progress.empty()) {
            text += "\n" + progress;
        }
        const BbSaves::Checkpoint c = ReadCheckpoint(game, dir / inner);
        if (c.known) {
            text += "\n" + fmt::format(fmt::runtime(T("Chapter {}")), c.chapter) + " " + c.chapter_title +
                    " \xC2\xB7 " +
                    (c.number ? fmt::format(fmt::runtime(T("Checkpoint {}")), c.number) : std::string(T("Cutscene")));
        }
        const std::string date = FirstLine(dir / "saved.txt");
        if (!date.empty()) {
            text += "\n" + fmt::format(fmt::runtime(T("Kept {}")), date);
        }
        std::snprintf(label, label_size, "%s", text.c_str());
        picture[0] = 0;
        std::error_code ec;
        for (const char* file : {"thumb.png", "icon0.png"}) {
            const fs::path p = dir / (inner + ".sce_sys") / file;
            if (fs::file_size(p, ec) > 0 && !ec) {
                std::snprintf(picture, picture_size, "%s", Utf8(p).c_str());
                break;
            }
            ec.clear();
        }
        used = 1;
    });
    return used;
}

namespace {
int list_pick = -1; // Undo picked (UndoOverwrite + index), waiting for the game to open that save; guarded by `lock`
// A game picked to be saved over ("Where to save", Save game onto another game): its Undo copy is taken when the
// game opens it to write it (bbport_saves_before_mount), so a pick the game does not go on with keeps every Undo
// copy as it was. Guarded by `lock`.
std::string overwrite_pick;
}

// Undo picked in the Load list: put back as the game opens that save next (bbport_saves_before_mount), so a load the
// game does not go on with (a declined question, a new list) changes nothing. 1 when there is a kept game.
extern "C" int bbport_saves_list_pick(int index) {
    int ok = 0;
    Guarded("load from the save list", [&] {
        std::lock_guard guard(lock);
        const int game = BbSaves::Game();
        if (game && index >= UndoOverwrite && !UndoName(game, index - UndoOverwrite).empty()) {
            list_pick = index;
            ok = 1;
        }
    });
    return ok;
}

// A new list, or the game's dialog closed without a pick: an Undo waiting for the mount is forgotten.
extern "C" void bbport_saves_list_cancel(void) {
    std::lock_guard guard(lock);
    list_pick = -1;
    fresh_pick.clear();
    overwrite_pick.clear();
    BbThumbnail::NotByHand();
}

namespace {
// (lock held) `dir` as it is now kept as the newest Undo copy, the older ones moved along. False (logged) when not.
bool KeepForUndo(int game, const std::string& dir) {
    std::error_code ec;
    const fs::path saves = SavesDir();
    if (!fs::exists(saves / dir / "USR-DATA", ec)) {
        return false;
    }
    // The same save kept again (the same game saved over twice without being written in between): nothing new.
    std::string now, kept;
    if (UndoName(game, 0) == dir && ReadShared(saves / dir / "USR-DATA", now) &&
        ReadShared(OverwriteDir(game, 0) / dir / "USR-DATA", kept) && now == kept) {
        std::printf("Saves: %s is already the newest Undo copy\n", dir.c_str());
        return true;
    }
    fs::create_directories(GameBackups(game), ec);
    const fs::path incoming = GameBackups(game) / "overwrite.incoming";
    std::string error;
    fs::remove_all(incoming, ec);
    if (!CopySave(saves, incoming, dir, error) || !WriteSmall(incoming / "name.txt", dir + "\n") ||
        !WriteSmall(incoming / "saved.txt", Now() + "\n")) {
        std::printf("Saves: %s could not be kept for Undo (%s)\n", dir.c_str(), error.c_str());
        fs::remove_all(incoming, ec);
        return false;
    }
    // The rotation: the oldest to the deleted folder (never removed), the others one along, the new one in front.
    // A step that fails leaves every copy where it is (each is a whole folder with its own name.txt).
    if (fs::exists(OverwriteDir(game, UndoKept - 1), ec) &&
        !MoveToDeleted(game, OverwriteDir(game, UndoKept - 1), "overwrite")) {
        return false;
    }
    for (int i = UndoKept - 2; i >= 0; --i) {
        if (fs::exists(OverwriteDir(game, i), ec)) {
            fs::rename(OverwriteDir(game, i), OverwriteDir(game, i + 1), ec);
            if (ec) {
                std::printf("Saves: the Undo copies could not be moved along (%s): %s not kept\n",
                            ec.message().c_str(), dir.c_str());
                return false;
            }
        }
    }
    fs::rename(incoming, OverwriteDir(game, 0), ec);
    if (ec) {
        std::printf("Saves: %s could not be kept for Undo (%s)\n", dir.c_str(), ec.message().c_str());
        return false;
    }
    std::printf("Saves: %s kept for Undo before the game saves over it\n", dir.c_str());
    return true;
}
} // namespace

// runtime_savedata.c, before the game opens a save (the mount can still fail: what the game plays on changes only
// once it is open, bbport_saves_mounted): an Undo picked in the Load list is put back as the game opens that save to
// read it. Opened to write instead (the load was not gone on with), the pick is forgotten. A failure leaves the save
// as it was and says so.
extern "C" void bbport_saves_before_mount(const char* dir, int read_only) {
    Guarded("Undo from the save list", [&] {
        std::lock_guard guard(lock);
        const int game = BbSaves::Game();
        if (!game || !dir || CampaignDigit(game, dir) < 0) {
            return;
        }
        // A game picked to be saved over: kept for Undo now, as the game opens it to write it.
        if (!read_only && overwrite_pick == dir) {
            overwrite_pick.clear();
            if (!runtime_checkpoint_practice()) {
                KeepForUndo(game, dir);
            }
        }
        if (list_pick < 0) {
            return;
        }
        const int kept = list_pick - UndoOverwrite;
        list_pick = -1;
        if (!read_only) {
            std::printf("Saves: the game saves instead of loading: Undo not applied\n");
            return;
        }
        const std::string name = UndoName(game, kept);
        if (name.empty() || name != dir || runtime_checkpoint_practice()) {
            std::printf("Saves: Undo not applied (%s)\n", name.empty()                   ? "nothing kept"
                                                          : runtime_checkpoint_practice() ? "practice mode"
                                                                                          : "the game opened another save");
            return;
        }
        std::string error;
        if (SwapUndo(game, name, error, kept)) {
            std::printf("Saves: %s put back as it was (the save it replaced is the next Undo)\n", name.c_str());
        } else {
            std::printf("Saves: %s could NOT be put back (%s): the save stays as it was\n", name.c_str(),
                        error.c_str());
        }
    });
}

// runtime_savedata.c, a save the game has opened (the mount succeeded): a campaign save is the one the game plays on
// (Continue, a pick in its list, a new save), and the save pictures follow it.
extern "C" void bbport_saves_mounted(const char* dir, int read_only, int practice) {
    Guarded("the game in play", [&] {
        const int game = BbSaves::Game();
        const int digit = game && dir ? CampaignDigit(game, dir) : -1;
        if (digit < 0) {
            return;
        }
        {
            std::lock_guard guard(lock);
            // A practice copy (practice mode) is what the game plays on now, never the game in play of the player's
            // own saves (active.txt): the list's "the one you are playing", Delete's guard and New save stay theirs.
            if (practice) {
                practice_digit = digit;
                std::scoped_lock name_lock{active_name_mutex};
                active_name = CampaignName(game, digit);
            } else {
                SetActiveDigit(game, digit);
            }
            std::error_code ec;
            if (!read_only && fresh_pick == dir) {
                fresh_pick.clear();
                if (fs::remove(SavesDir() / (std::string(dir) + ".sce_sys") / "thumb.png", ec)) {
                    std::printf("Saves: %s starts afresh: its picture goes until it is saved by hand\n", dir);
                }
            }
            if (read_only && continue_name == dir) {
                continue_name.clear();
                fs::last_write_time(SavesDir() / (std::string(dir) + ".sce_sys") / "param.bin", continue_time, ec);
            }
        }
        const std::string meta = std::string(dir) + ".sce_sys";
        BbThumbnail::CampaignOpened(meta);
        if (read_only) {
            BbThumbnail::Loading(meta);
        } else {
            BbThumbnail::Writing(meta);
        }
    });
}

// Undo, the one safety net of the game's lists: before the game saves over one of the player's games from
// Chapter Select or New Game (or the pause menu's Save game onto a game other than the one in play), that game is
// copied to <saves>.backups/u<game>/overwrite (its own name; name.txt, saved.txt). Load game offers it back
// ("Undo"); putting it back swaps, so the save it replaces becomes the next Undo.


// `dir` picked to be saved over (the game's "where to save" list): kept for Undo when the game opens it to write it
// (bbport_saves_before_mount). 1 when it is one of the player's games.
extern "C" int bbport_saves_keep_before_overwrite(const char* dir) {
    int ok = 0;
    Guarded("keep a save before it is saved over", [&] {
        std::lock_guard guard(lock);
        const int game = BbSaves::Game();
        std::error_code ec;
        if (!game || !dir || CampaignDigit(game, dir) < 0 || !fs::exists(SavesDir() / dir / "USR-DATA", ec)) {
            return;
        }
        overwrite_pick = dir;
        ok = 1;
    });
    return ok;
}

// Chapter Select or New Game over one of the games (runtime_services.c): its picture goes (the game's icon until it
// is saved by hand; the Undo copy made just before keeps the old one).
extern "C" void bbport_saves_fresh_start(const char* dir) {
    Guarded("fresh start", [&] {
        std::lock_guard guard(lock);
        const int game = BbSaves::Game();
        if (!game || !dir || CampaignDigit(game, dir) < 0) {
            return;
        }
        fresh_pick = dir; // done as the game writes it (bbport_saves_mounted)
    });
}

// The save Undo copy `index` (0 the newest) puts back (its name in `out`), 1 when there is one.
extern "C" int bbport_saves_undo_name(int index, char* out, size_t size) {
    std::lock_guard guard(lock);
    const int game = BbSaves::Game();
    const std::string name = game ? UndoName(game, index) : std::string();
    std::snprintf(out, size, "%s", name.c_str());
    return !name.empty();
}

// Undo copy `index` (0 the newest) deleted in the game's Load list: moved to <saves>.backups/u<game>/deleted/
// overwrite-<time>, never removed; the newer ones keep their places. 1 done.
extern "C" int bbport_saves_trash_undo(int index) {
    int ok = 0;
    Guarded("Undo delete", [&] {
        std::lock_guard guard(lock);
        const int game = BbSaves::Game();
        if (!game || UndoName(game, index).empty()) {
            return;
        }
        ok = MoveToDeleted(game, OverwriteDir(game, index), "overwrite");
    });
    return ok;
}
