// SPDX-License-Identifier: GPL-2.0-or-later
// tests/test_saves_safety.cpp: the overlay's save code (gpu/shim/bbport_saves.cpp) where a step cut short or a second
// pick could cost the player a save (review 2026-11-27b saves.md H3, M1, M2, W1, W2, m5): Undo copies kept in a
// rotation and only when the game writes the save, the last practice session kept at the next jump, Keep this
// progress copied beside its place, practice mounts never the game in play, the start-up check of folders a swap
// left aside, one load request per game. The saves are made-up files (no checkpoint is read); the game's side is
// stubbed. Run in a throwaway folder (its name has a space and an accented letter).
//   ninja -C out/gpu saves-safety-test && out/gpu/saves-safety-test <scratch folder>
#include "bbport_saves.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace fs = std::filesystem;

// ---- the game's side -------------------------------------------------------------------------------------------
static std::string saves_dir;
static int mounted = 0, restarts = 0, practice = 0;
extern "C" {
int runtime_savedata_dir(char* out, size_t size) {
    std::snprintf(out, size, "%s", saves_dir.c_str());
    return 0;
}
int runtime_savedata_mounted(void) { return mounted; }
int runtime_savedata_trash_save(const char*) { return -1; }
void runtime_restart(void) { ++restarts; }
void runtime_checkpoint_request(uint32_t) {}
int runtime_checkpoint_practice(void) { return practice; }
void runtime_checkpoint_set_practice(int on) { practice = on; }
int runtime_checkpoint_result(void) { return 0; }
int runtime_checkpoint_available(void) { return 1; }
void bbport_saves_apply_pending(void);
void bbport_saves_before_mount(const char* dir, int read_only);
void bbport_saves_mounted(const char* dir, int read_only, int practice);
int bbport_saves_keep_before_overwrite(const char* dir);
void bbport_saves_list_cancel(void);
int bbport_saves_undo_name(int index, char* out, size_t size);
void bbport_saves_active_name(char* out, size_t size);
}
namespace BbI18n {
const char* T(const char* english) { return english; }
const char* Language() { return "en"; }
} // namespace BbI18n
namespace BbThumbnail {
void Loading(const std::string&) {}
void CampaignOpened(const std::string&) {}
void Writing(const std::string&) {}
void NotByHand() {}
} // namespace BbThumbnail

// ---- helpers ---------------------------------------------------------------------------------------------------
static int failures = 0, checks = 0;
static fs::path root, saves, backups;

static void check(bool ok, const std::string& what) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", what.c_str());
    }
}
static std::string u8(const fs::path& p) {
    const auto s = p.u8string();
    return std::string(s.begin(), s.end());
}
static std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}
// A made-up U3 campaign save `name` (its two folders) holding `text`, in `folder`.
static void make_save(const fs::path& folder, const std::string& name, const std::string& text) {
    fs::create_directories(folder / name);
    fs::create_directories(folder / (name + ".sce_sys"));
    std::ofstream(folder / name / "USR-DATA", std::ios::binary) << text;
    std::ofstream(folder / (name + ".sce_sys") / "param.bin", std::ios::binary) << std::string(1328, 'p');
}
static std::string save_of(const fs::path& folder, const std::string& name) {
    return read_file(folder / name / "USR-DATA");
}
// The game opens `dir` to write it and writes `text` (as the game would, through the mount).
static void game_writes(const std::string& dir, const std::string& text) {
    bbport_saves_before_mount(dir.c_str(), 0);
    bbport_saves_mounted(dir.c_str(), 0, 0);
    std::ofstream(saves / dir / "USR-DATA", std::ios::binary) << text;
}
static std::string undo_name(int index) {
    char name[64] = {};
    return bbport_saves_undo_name(index, name, sizeof(name)) ? name : "";
}
static fs::path undo_dir(int index) {
    return backups / "u3" / (index ? "overwrite-" + std::to_string(index + 1) : std::string("overwrite"));
}
static size_t count_in(const fs::path& dir) {
    std::error_code ec;
    size_t n = 0;
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); ++it) {
        ++n;
    }
    return n;
}

int main(int argc, char** argv) {
    if (argc != 2) {
        std::printf("usage: saves-safety-test <scratch>\n");
        return 2;
    }
#ifdef _WIN32
    _putenv("BB_EXE=big3-ps4_Shipping.elf");
#else
    setenv("BB_EXE", "big3-ps4_Shipping.elf", 1);
#endif
    root = fs::u8path(argv[1]) / fs::u8path("user caf\xC3\xA9 saves");
    fs::remove_all(root);
    saves = root / "savedata" / "1" / "CUSA02343";
    backups = root / "savedata" / "1" / "CUSA02343.backups";
    saves_dir = u8(saves);
    fs::create_directories(saves);
    make_save(saves, "SAVEDATA030", "game1 ch18");
    make_save(saves, "SAVEDATA031", "game2 ch5");

    // W2. A start after a swap cut short: the save set aside goes back to its missing name, a leftover copy goes to
    // the deleted folder (never removed), and nothing odd is left beside the saves.
    fs::rename(saves / "SAVEDATA031", saves / "SAVEDATA031.bbswap");
    fs::create_directories(saves / "SAVEDATA032.bbnew");
    std::ofstream(saves / "SAVEDATA032.bbnew" / "USR-DATA") << "half a copy";
    bbport_saves_apply_pending();
    check(save_of(saves, "SAVEDATA031") == "game2 ch5" && !fs::exists(saves / "SAVEDATA031.bbswap"),
          "W2 a save set aside by a swap cut short is put back");
    check(!fs::exists(saves / "SAVEDATA032.bbnew") && count_in(backups / "u3" / "deleted") == 1,
          "W2 a leftover copy moves to the deleted folder");

    // H3. Undo: the copy is taken when the game writes the save, not at the pick; a pick not gone on with keeps the
    // Undo copies as they were; two overwrites keep both saves.
    bbport_saves_mounted("SAVEDATA030", 1, 0);
    check(bbport_saves_keep_before_overwrite("SAVEDATA030") == 1, "H3 pick: Game 1 to be saved over");
    check(undo_name(0).empty(), "H3 no copy at the pick");
    bbport_saves_list_cancel();   // the player went back (a new list): the pick is forgotten
    game_writes("SAVEDATA030", "game1 ch18 autosave");
    check(undo_name(0).empty(), "H3 a pick not gone on with keeps nothing");
    bbport_saves_keep_before_overwrite("SAVEDATA030");
    game_writes("SAVEDATA030", "game1 ch3");                // Chapter Select ch 3 over Game 1
    check(undo_name(0) == "SAVEDATA030" && save_of(undo_dir(0), "SAVEDATA030") == "game1 ch18 autosave",
          "H3 Undo keeps Game 1 at ch 18 as the game writes ch 3");
    bbport_saves_keep_before_overwrite("SAVEDATA030");
    game_writes("SAVEDATA030", "game1 ch5");                // Chapter Select ch 5 over Game 1 again
    check(save_of(undo_dir(0), "SAVEDATA030") == "game1 ch3" && save_of(undo_dir(1), "SAVEDATA030") == "game1 ch18 autosave",
          "H3 a second overwrite keeps both: ch 3 newest, ch 18 next");
    bbport_saves_keep_before_overwrite("SAVEDATA031");
    game_writes("SAVEDATA031", "game2 new");                // another game saved over
    bbport_saves_keep_before_overwrite("SAVEDATA030");
    game_writes("SAVEDATA030", "game1 ch7");
    check(save_of(undo_dir(0), "SAVEDATA030") == "game1 ch5" && save_of(undo_dir(1), "SAVEDATA031") == "game2 ch5" &&
              save_of(undo_dir(2), "SAVEDATA030") == "game1 ch3",
          "H3 three Undo copies, newest first");
    const size_t deleted_before = count_in(backups / "u3" / "deleted");
    bbport_saves_keep_before_overwrite("SAVEDATA031");
    game_writes("SAVEDATA031", "game2 newer");
    check(count_in(backups / "u3" / "deleted") == deleted_before + 1, "H3 the oldest Undo copy moves to deleted");
    bbport_saves_keep_before_overwrite("SAVEDATA031");
    bbport_saves_before_mount("SAVEDATA031", 0);          // kept as it is now ("game2 newer")
    check(count_in(backups / "u3" / "deleted") == deleted_before + 2, "H3 kept again: one more moves along");
    bbport_saves_keep_before_overwrite("SAVEDATA031");
    bbport_saves_before_mount("SAVEDATA031", 0);          // the same save again: no new copy pushes one out
    check(count_in(backups / "u3" / "deleted") == deleted_before + 2, "H3 the same save is not kept twice");
    check(!fs::exists(backups / "u3" / "overwrite.incoming"), "H3 no temporary folder left");

    // W1. Practice mode: the game plays on a practice copy of Game 2; the game in play (active.txt) stays Game 1.
    std::string message;
    bbport_saves_mounted("SAVEDATA030", 0, 0);
    check(read_file(backups / "u3" / "active.txt") == "0\n", "W1 Game 1 is in play");
    check(BbSaves::StartPractice(message) && practice == 1, "W1 practice starts: " + message);
    bbport_saves_mounted("SAVEDATA031", 0, 1);
    check(read_file(backups / "u3" / "active.txt") == "0\n", "W1 a practice mount leaves the game in play as it was");
    char playing[32];
    bbport_saves_active_name(playing, sizeof(playing));
    check(std::string(playing) == "SAVEDATA031", "W1 the list marks the practice copy played on");

    // M1. The practice copy is played on; the next practice start (a jump after a restart) keeps it, not erases it.
    std::ofstream(backups / "u3" / "practice" / "SAVEDATA031" / "USR-DATA", std::ios::binary) << "practice progress";
    practice = 0;   // (a restart ends practice mode)
    check(BbSaves::StartPractice(message), "M1 practice starts again: " + message);
    bool kept = false;
    for (const auto& e : fs::directory_iterator(backups / "u3")) {
        if (u8(e.path().filename()).rfind("kept-", 0) == 0 &&
            save_of(e.path(), "SAVEDATA031") == "practice progress") {
            kept = true;
        }
    }
    check(kept, "M1 the last session's practice progress is kept (kept-<time>)");
    check(save_of(backups / "u3" / "practice", "SAVEDATA031") == "game2 newer", "M1 the new practice copy is fresh");

    // M2 + m5. Keep this progress: one request file per game; at the start the practice save becomes a new game,
    // copied beside its place, and only that practice copy leaves the practice folder.
    std::ofstream(backups / "u3" / "practice" / "SAVEDATA031" / "USR-DATA", std::ios::binary) << "keep me";
    std::ofstream(backups / "u3" / "practice" / "SAVEDATA030" / "USR-DATA", std::ios::binary) << "also played";
    bbport_saves_mounted("SAVEDATA031", 0, 1);
    check(BbSaves::KeepPractice(message), "M2 keep requested: " + message);
    check(read_file(backups / "pending-load-u3.txt") == "u3 practice-new SAVEDATA031 SAVEDATA032\n",
          "m5 the request is U3's own file, for the save played on");
    std::ofstream(backups / "pending-load.txt", std::ios::binary) << "u1 continue SAVEDATA010\n";   // an older build's request for U1
    practice = 0;
    bbport_saves_apply_pending();
    check(save_of(saves, "SAVEDATA032") == "keep me" && fs::exists(saves / "SAVEDATA032.sce_sys"),
          "M2 the practice save is a new game");
    check(!fs::exists(saves / "SAVEDATA032.bbkeep") && !fs::exists(saves / "SAVEDATA032.sce_sys.bbkeep"),
          "M2 no copy left beside it");
    check(!fs::exists(backups / "pending-load-u3.txt"), "M2 the request is done once");
    check(read_file(backups / "pending-load.txt") == "u1 continue SAVEDATA010\n", "m5 U1's request stays for U1");
    check(!fs::exists(backups / "u3" / "practice" / "SAVEDATA031") &&
              save_of(backups / "u3" / "practice", "SAVEDATA030") == "also played",
          "M1 only the kept save leaves the practice folder");
    check(read_file(backups / "u3" / "active.txt") == "2\n", "M2 the new game is in play");

    fs::remove_all(root);
    std::printf("%s: %d checks, %d failures\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
