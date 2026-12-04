// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: starting straight into play (bbport_start.h, docs/START.md).

#include "bbport_start.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <imgui.h>

#include "bbport_i18n.h"
#include "bbport_menu_rows.h"
#include "bbport_overlay.h"
#include "bbport_saves.h"

extern "C" {
volatile extern int runtime_title_shown; // runtime_menumouse.c: a game menu showed (the title, after the boot)
int runtime_savedata_mounted(void);      // runtime_savedata.c
int runtime_savedata_has_campaign(int game); // runtime_savedata.c: a campaign save of this game exists
int runtime_savedata_has_profile(int game);  // runtime_savedata.c: the game's profile save exists
int runtime_savedata_has_collection_profile(void); // runtime_savedata.c: the collection's profile save exists
int runtime_start_language_list(int game, int code, uint64_t image); // runtime_start.c: the first-start list is up
int runtime_start_answer_language(int game, int code, uint64_t image); // runtime_start.c: a fresh profile's language
int runtime_checkpoint_practice(void);   // runtime_checkpoint.c
/// runtime_start.c: the game's own Continue, at the title, on the game's thread: 1 made, 0 not yet (the title is
/// not ready for it), -1 not in this release (`why` says).
int runtime_start_continue(int game, int code, uint64_t image, int boot, const char** why);
/// runtime_start.c: the Continue can be made before the title (the save in play is read): 1 yes, 0 not yet, -1 no boot
/// route in this release.
int runtime_start_boot_ready(int game, int code, uint64_t image);
int runtime_start_boot_entered(int game, int code, uint64_t image); // runtime_start.c: the title task entered (U2)
int runtime_start_menu_page(int game, int code, uint64_t image);   // runtime_start.c: U3 host page at a boot start
void runtime_start_u1_trophies(int game, int code, uint64_t image); // runtime_start.c: U1's trophy start, once
/// probe.c: the start ends: the title tasks may want their title levels again (title 1: the game stays at its title
/// with no load under way; Uncharted 2 then gets the request its title task skipped)
void runtime_start_release_title_level(int title);
void runtime_start_title_level_frame(void); // probe.c: each frame hook (a skipped title level request to make)
void runtime_start_use_title_route(void); // runtime_start.c: the title's items from here on (the fallback)
int runtime_start_env(const char* name);   // probe.c: a start variable is set (not empty, not "0")
uint64_t runtime_file_bytes_read(void);    // runtime_file.c: the game's file reads so far
int runtime_menumouse_open(void);          // runtime_menumouse.c: a game menu or message on screen
void runtime_start_trace(int game, int code, uint64_t image, double ms); // runtime_start.c: BB_START_TRACE=1
int runtime_start_slot_status(int game, int code, uint64_t image, int i); // runtime_start.c: BB_START_TRACE=1
extern void (*bbgpu_thread_stack_dump)(const char* reason); // bbgpu.cpp (probe.c): every thread's stack, once
}
namespace Vulkan {
extern std::atomic<u32> g_bb_compiles_total; // vk_pipeline_cache.cpp: pipelines compiled for the game's draws
}

namespace BbStart {
namespace {

using BbI18n::T;

constexpr double TitleWait = 1.0;     ///< the title up (and the shaders ready) this long, then the start
constexpr double FirstPageMax = 30.0; ///< a new profile: for the game's first page once a menu showed
constexpr double WaitMax = 300.0;     ///< for the title, from the shaders ready (a cold driver cache rebuilds first)
constexpr double BootMax = 20.0;      ///< the boot's save reads, from the shaders ready (they end within a second)
constexpr double LoadMax = 120.0;     ///< the jump or Continue to play, while the load stands still
constexpr double LoadCap = 600.0;     ///< ... and while it goes on (a load that never ends)
constexpr double ContinueTry = 20.0;  ///< the title not taking the Continue this long: given up
constexpr double PlayFor = 2.0;       ///< gameplay frames in a row: play began
constexpr double DirectMax = 30.0;    ///< a direct Continue's load standing still this long: the title's items once
constexpr double StallFor = 10.0;     ///< no file read, no pipeline, no late frame this long: the load stands still

s64 NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
double Seconds(s64 ns) {
    return double(ns) * 1e-9;
}

enum class Kind { None, Checkpoint, Continue };

struct Start {
    std::mutex mutex;
    std::atomic<Phase> phase{Phase::Off};
    Kind kind = Kind::None;
    bool read = false;
    std::atomic<u32> requested_task{0}; ///< the benchmark's
    std::string id;                     ///< BB_START_CHECKPOINT as given
    std::string target = "";
    std::string fail;
    s64 first_ns = 0, title_ns = 0, phase_ns = 0;
    std::atomic<s64> gameplay_ns{0};
    /// a frame without the 3D scene since the jump or Continue (its loading screen or black): the scene frames after it
    /// are the level's (a start at the title keeps drawing the title's scene until the load takes over)
    std::atomic<bool> load_gap{false};
    bool title_route = false; ///< the Continue fell back to the title's items (or the boot route is gone)
    bool boot = false;        ///< the start is made at the boot, before the title (BB_START_VIA_TITLE=1: never)
    s64 boot_ns = 0;
    s64 prep_ns = 0;          ///< the shader preparation seen finished
    /// the load's progress: the last frame hook that saw the game read its files, compile a pipeline or come late
    /// (its thread busy) - a slow load goes on, a load that waits (for nothing, or for an answer) stands still
    s64 progress_ns = 0, hook_ns = 0;
    u64 progress_bytes = 0;
    u32 progress_compiles = 0;
    s64 ready_ns = 0;
    bool item_made = false; ///< the boot route's Continue start item was run
    bool cover_off_logged = false;
    int fresh_profile = -1;   ///< no profile save at the first frame hook: the game asks for its language first
    bool language_answered = false;
    s64 first_page_ns = 0;    ///< the title showed and the game's first page (language list or title) is awaited
};
Start s;

void Enter(Phase p, s64 now) {
    s.phase_ns = now;
    if (p == Phase::Loading) {
        s.load_gap.store(false, std::memory_order_relaxed);
        s.progress_ns = now;
    }
    s.phase.store(p, std::memory_order_release);
}

/// Seconds since the load last showed progress.
double StillSeconds(s64 now) {
    return Seconds(now - s.progress_ns);
}

/// The start ends without play. `title`: the game stays at its title with no load under way (its title level is
/// wanted); false while a load the game took may still go on, or with a message of the game's on screen.
void Fail(std::string why, s64 now, bool title = true) {
    runtime_start_release_title_level(title ? 1 : 0);
    std::printf("Start: %s: %s; the game stays at its title\n", s.target.c_str(), why.c_str());
    std::fflush(stdout);
    std::scoped_lock lock{s.mutex};
    s.fail = std::move(why);
    Enter(Phase::Failed, now);
}

/// The checkpoint BB_START_CHECKPOINT names, among the running game's playable ones (the Checkpoints page's list).
bool Resolve(const std::string& id, BbSaves::Checkpoint& out) {
    const std::vector<BbSaves::Checkpoint> list = BbSaves::Checkpoints();
    std::string text = id;
    if (text.rfind("0x", 0) == 0 || text.rfind("0X", 0) == 0) {
        text = text.substr(2);
    }
    const bool hex = text.size() == 8 && text.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
    const u32 task = hex ? u32(std::strtoul(text.c_str(), nullptr, 16)) : 0;
    const int number = !id.empty() && id[0] == '#' ? std::atoi(id.c_str() + 1) : 0;
    for (const BbSaves::Checkpoint& c : list) {
        if ((hex && c.task == task) || (number > 0 && c.number == number) || (!hex && !number && c.name == id)) {
            out = c;
            return true;
        }
    }
    return false;
}

/// The variables, once (the game's first frame hook).
void ReadRequest() {
    s.read = true;
    if (const u32 task = s.requested_task.load()) {
        char text[16];
        std::snprintf(text, sizeof(text), "%08x", task);
        s.kind = Kind::Checkpoint;
        s.id = text;
    } else if (runtime_start_env("BB_START_CHECKPOINT")) {
        // (the variables read as probe.c reads them, which turns on the boot's patches for a start)
        s.kind = Kind::Checkpoint;
        s.id = std::getenv("BB_START_CHECKPOINT");
    } else if (runtime_start_env("BB_START_CONTINUE")) {
        s.kind = Kind::Continue;
    }
    if (s.kind == Kind::None) {
        return;
    }
    s.target = s.kind == Kind::Continue ? "Continue" : "checkpoint " + s.id;
    std::printf("Start: straight into play: %s (at the boot; else when the title is up)\n", s.target.c_str());
    std::fflush(stdout);
    Enter(Phase::Waiting, NowNs());
}

} // namespace

Phase Current() {
    return s.phase.load(std::memory_order_acquire);
}

const char* FailText() {
    return s.fail.c_str();
}

const char* Target() {
    return s.target.c_str();
}

void RequestCheckpoint(uint32_t task) {
    s.requested_task.store(task);
}

/// BB_START_TRACE=1 (diagnosis): the frame hook's gaps, the save manager and menu host (runtime_start.c), the
/// presenter's scene frames, with the time since the first frame hook; until 30 s after it.
bool Tracing() {
    static const bool on = [] {
        const char* v = std::getenv("BB_START_TRACE");
        return v && v[0] == '1';
    }();
    return on && s.first_ns && Seconds(NowNs() - s.first_ns) < 30.0;
}

/// BB_START_TRACE=1: every thread's stack into the log once (probe.c), when the frame hook stood still or a save
/// request was in progress for 1.5 s: what the game waits for.
std::atomic<s64> hook_ns{0};
std::atomic<int> hook_game{0}, hook_code{0};
std::atomic<u64> hook_image{0};
void StartWatchdog() {
    std::thread([] {
        s64 busy_since[4] = {};
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (!Tracing()) {
                if (s.first_ns) {
                    return;
                }
                continue;
            }
            const s64 now = NowNs(), hook = hook_ns.load();
            std::string why;
            if (hook && Seconds(now - hook) > 1.5) {
                why = "start trace: the frame hook stood still 1.5 s";
            }
            for (int i = 0; i < 4; ++i) {
                const int st = runtime_start_slot_status(hook_game.load(), hook_code.load(), hook_image.load(), i);
                busy_since[i] = st == 2 ? (busy_since[i] ? busy_since[i] : now) : 0;
                if (busy_since[i] && Seconds(now - busy_since[i]) > 1.5) {
                    why = "start trace: save slot " + std::to_string(i) + " in progress 1.5 s";
                }
            }
            if (!why.empty()) {
                std::printf("StartTrace %8.1f ms: %s: thread stacks\n", Seconds(now - s.first_ns) * 1000.0, why.c_str());
                std::fflush(stdout);
                if (bbgpu_thread_stack_dump) {
                    bbgpu_thread_stack_dump(why.c_str());
                }
                return;
            }
        }
    }).detach();
}

void SceneFrame(bool gameplay) {
    if (Tracing()) {
        static int last = -1;
        static u64 frames = 0;
        ++frames;
        if (int(gameplay) != last) {
            std::printf("StartTrace %8.1f ms: presenter: %s frames from frame %llu\n",
                        Seconds(NowNs() - s.first_ns) * 1000.0, gameplay ? "scene" : "no-scene",
                        (unsigned long long)frames);
            last = int(gameplay);
        }
    }
    if (!gameplay) {
        if (Current() == Phase::Loading) {
            s.load_gap.store(true, std::memory_order_relaxed);
        }
        s.gameplay_ns.store(0, std::memory_order_relaxed);
    } else if (!s.gameplay_ns.load(std::memory_order_relaxed)) {
        s.gameplay_ns.store(NowNs(), std::memory_order_relaxed);
    }
}

double GameplaySeconds() {
    const s64 since = s.gameplay_ns.load(std::memory_order_relaxed);
    return since ? Seconds(NowNs() - since) : 0.0;
}

bool Covering() {
    // The cover goes with the level's first frame (the game's own fade-in shows), not 2 s later when play is
    // counted as begun: its music and sounds started under the black cover meanwhile (user, 2026-11-27).
    const Phase p = Current();
    return p == Phase::Waiting ||
           (p == Phase::Loading && !(s.load_gap.load(std::memory_order_relaxed) &&
                                     s.gameplay_ns.load(std::memory_order_relaxed) != 0));
}

bool HoldsInput() {
    const Phase p = Current();
    return p == Phase::Waiting || p == Phase::Loading;
}

void Draw(float scale, ImFont* game_font) {
    // BB_START_COVER=0 (diagnosis): no cover, the picture under it shows (the controls are still held)
    static const bool cover = [] {
        const char* v = std::getenv("BB_START_COVER");
        return !(v && v[0] == '0');
    }();
    if (!cover || !Covering()) {
        return;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImVec2 min = viewport->WorkPos;
    const ImVec2 max(min.x + viewport->WorkSize.x, min.y + viewport->WorkSize.y);
    ImDrawList* list = ImGui::GetBackgroundDrawList();
    list->AddRectFilled(min, max, IM_COL32(0, 0, 0, 255));
    std::string text;
    {
        std::scoped_lock lock{s.mutex};
        text = s.kind == Kind::Continue ? T("Continuing your game...")
                                        : std::string(T("Starting at the checkpoint...")) ;
    }
    ImFont* font = game_font ? game_font : ImGui::GetFont();
    const float size = 26.0f * scale;
    const ImVec2 extent = font->CalcTextSizeA(size, 1e9f, 0.0f, text.c_str());
    list->AddText(font, size, ImVec2(max.x - extent.x - 48.0f * scale, max.y - extent.y - 40.0f * scale),
                  BbMenuStyle::U32(BbMenuStyle::Sand), text.c_str());
}

} // namespace BbStart

namespace BbStart {
namespace {

/// The boot route is gone for this start (a check of its code failed, or it was not taken): the title's items.
void ToTitleRoute(const char* why) {
    s.boot = false;
    s.title_route = true;
    s.title_ns = 0;
    runtime_start_use_title_route();
    std::printf("Start: %s: at the title instead\n", why);
    std::fflush(stdout);
}

/// Each frame hook while the start runs: what shows that a load goes on (the game reads its files, compiles a
/// pipeline for its draws, or its thread was busy: the hook came late).
void NoteProgress(s64 now) {
    const u64 bytes = runtime_file_bytes_read();
    const u32 compiles = Vulkan::g_bb_compiles_total.load(std::memory_order_relaxed);
    if (bytes != s.progress_bytes || compiles != s.progress_compiles || (s.hook_ns && Seconds(now - s.hook_ns) > 1.0)) {
        s.progress_ns = now;
    }
    s.progress_bytes = bytes;
    s.progress_compiles = compiles;
    s.hook_ns = now;
}

} // namespace
} // namespace BbStart

// ---- the game's thread (runtime_checkpoint.c: the menu manager's frame hook, before the jump it may ask for) ------
extern "C" void bbport_start_game_frame(int game, int code, uint64_t image) {
    using namespace BbStart;
    if (!s.read) {
        ReadRequest();
    }
    runtime_start_title_level_frame();
    const Phase phase = Current();
    const s64 now = NowNs();
    if (phase != Phase::Off && !s.first_ns) {
        s.first_ns = now;
    }
    if (Tracing()) {
        static s64 last_ns = 0;
        const double ms = Seconds(now - s.first_ns) * 1000.0;
        if (last_ns && Seconds(now - last_ns) > 0.05) {
            std::printf("StartTrace %8.1f ms: frame hook gap %.0f ms\n", ms, Seconds(now - last_ns) * 1000.0);
        }
        last_ns = now;
        if (!hook_ns.load()) {
            hook_game = game;
            hook_code = code;
            hook_image = image;
            StartWatchdog();
        }
        hook_ns = now;
        runtime_start_trace(game, code, image, ms);
    }
    if (phase == Phase::Off || phase == Phase::Playing || phase == Phase::Failed) {
        return;
    }
    NoteProgress(now);
    if (!s.prep_ns && BbOverlay::PreparationFinished()) {
        s.prep_ns = now;
    }
    if (phase == Phase::Waiting && s.kind == Kind::Continue && !runtime_savedata_has_campaign(game)) {
        // A fresh install: nothing to continue (the game's Continue would have no save either).
        Fail("this game has no save to continue", now);
        return;
    }
    if (phase == Phase::Waiting && s.fresh_profile < 0) {
        // Either profile save missing: the game's own profile (SAVEDATA03P) or the collection's (SAVEDATA0CC, which
        // holds the language picked in the first-start list: with only 03P moved aside the game did not ask again).
        s.fresh_profile = runtime_savedata_has_profile(game) && runtime_savedata_has_collection_profile() ? 0 : 1;
    }
    if (phase == Phase::Waiting && game == 3 && s.fresh_profile == 1 && !s.language_answered) {
        // A new profile (a new install): the game may ask for its language before anything else, its first-start
        // language list (the European releases; whether it asks is the game's own decision, read from its menu host
        // once the title is up: runtime_start.c). It is answered when it shows, the game's own way, with the row this
        // copy's list has for the launcher's Language, and the start waits for that (the profile it saves then). A
        // jump made before it reached play with a black picture (run fr1).
        // The list comes with the title, and the start holds the title back (the title task does not ask for its
        // title level until the start ends, probe.c): on a new profile the title route from the beginning, else the
        // start waited for a list it was itself keeping away - a black picture until the 300 s limit (a player's
        // first U3 checkpoint start, 2026-11-30: every U3 checkpoint, U1 and U2 fine).
        if (!s.title_route) {
            ToTitleRoute("a new profile: the game may ask for its language first, with the title");
        }
        if (!runtime_title_shown) {
            if (s.prep_ns && Seconds(now - s.prep_ns) > WaitMax) {
                Fail("the game's first-start screen did not come within 300 s", now);
            }
            return;
        }
        const int list = runtime_start_language_list(game, code, image);
        if (list == -1) {
            // neither the language list nor the title's own page yet
            if (!s.first_page_ns) {
                s.first_page_ns = now;
            }
            if (Seconds(now - s.first_page_ns) > FirstPageMax) {
                Fail("a new profile: neither the game's language list nor its title page came within 30 s", now);
            }
            return;
        }
        s.language_answered = true;
        if (list == 0) {
            std::printf("Start: a new profile: the game does not ask for its language (no first-start list in this "
                        "copy, or the collection's profile has a language): the start goes on\n");
            std::fflush(stdout);
            return;
        }
        if (list < 0 || !runtime_start_answer_language(game, code, image)) {
            // not answered (the reason is in the log): the game's list stays up for the player to pick from
            Fail("a new profile: the game's first-start language list is not answered, pick the language in it", now);
        }
        return;
    }
    if (phase == Phase::Waiting) {
        // The boot route: the start as soon as the game has read the save in play (its own Continue test), before
        // its title task builds the title: no title picture, title music or menu sounds. Else (no boot route in this
        // release, BB_START_VIA_TITLE=1, or the boot route's fallback) at the title, as before. A boot route whose
        // code checks fail is gone for this start (they fail the same way every frame): the title route then.
        static const bool via_title = [] {
            const char* v = std::getenv("BB_START_VIA_TITLE");
            return v && v[0] == '1';
        }();
        const bool boot_route = !via_title && !s.title_route && runtime_start_boot_ready(game, code, image) >= 0;
        if (s.kind == Kind::Continue && boot_route && !s.item_made) {
            // The Continue's start item (the session set-up) at once, at the first frame hook; the load once the
            // boot's save reads are done (below).
            const char* why = "";
            if (runtime_start_continue(game, code, image, 2, &why) < 0) {
                ToTitleRoute((std::string("no boot route (") + why + ")").c_str());
                return;
            }
            s.item_made = true;
        }
        if (boot_route && !s.boot && !runtime_savedata_mounted() && s.prep_ns) {
            // ready: the save in play read and the save manager idle by the game's own test (its requests, the start
            // item set-up's own among them, all done) - at once, no idle time on top: the title task's update asks for
            // its title level (U3 title-screen, ~0.65 s after the first frame hook) unless a load is under way, and
            // with half a second of idle on top the Continue lost that race in one of two runs (c3_cont: the title
            // level loaded under the cover, play 1.1 s later; c3b_cont won it). The reads end ~0.15 s in (c3b trace).
            // Both starts follow the title task's entry into the menu host, which resets the host to its black title
            // state (runtime_start.c runtime_start_boot_entered): made before it, a start was undone by it.
            const bool ready = runtime_start_boot_ready(game, code, image) == 1;
            if (ready && !s.ready_ns) {
                s.ready_ns = now;
            }
            if (ready && runtime_start_boot_entered(game, code, image)) {
                s.boot = true;
                s.boot_ns = now;
                std::printf("Start: the save in play is read, the saves idle (%.1f s after the first frame hook): the %s at the "
                            "boot, before the title%s\n",
                            Seconds(now - s.first_ns), s.kind == Kind::Continue ? "Continue" : "jump",
                            runtime_title_shown ? " (the title is up already)" : "");
                std::fflush(stdout);
            }
        }
        if (s.boot && s.kind == Kind::Continue) {
            const char* why = "";
            const int r = runtime_start_continue(game, code, image, 1, &why);
            if (r < 0) {
                ToTitleRoute((std::string("no boot route (") + why + ")").c_str());
            } else if (r > 0) {
                std::printf("Start: the Continue made at the boot (%s)\n", why);
                std::fflush(stdout);
                s.gameplay_ns.store(0);
                Enter(Phase::Loading, now);
            } else if (Seconds(now - s.boot_ns) > ContinueTry) {
                ToTitleRoute("the boot Continue was not taken in 20 s (fallback)");
            }
            return;
        }
        if (!s.boot) {
            // A release with the boot route waits for it (the boot's save reads), not for the title: the start item
            // made at the first frame hook opens the main menu page, which counts as the title (Uncharted 1 1.02:
            // the title's Continue came 1.1 s in, before the boot had read the save, and loaded nothing; run u1a).
            // The reads end within a second of the shaders being ready: a boot that has not read its saves 20 s
            // after that (a save it never mounts, a slot that stays mounted) gets the title's items instead.
            // The waits count from the shader preparation's end (its page shows over the cover meanwhile).
            if (boot_route) {
                if (s.prep_ns && Seconds(now - s.prep_ns) > BootMax) {
                    ToTitleRoute("the boot did not read its saves within 20 s");
                }
                return;
            }
            if (!runtime_title_shown || !s.prep_ns) {
                if (s.prep_ns && Seconds(now - s.prep_ns) > WaitMax) {
                    Fail("the title did not come within 300 s", now);
                }
                return;
            }
            if (!s.title_ns) {
                s.title_ns = now;
                std::printf("Start: title on screen, shaders ready (%.1f s after the first frame)\n",
                            Seconds(now - s.first_ns));
            }
            if (Seconds(now - s.title_ns) < TitleWait || runtime_savedata_mounted()) {
                return;
            }
        }
        if (s.kind == Kind::Checkpoint) {
            BbSaves::Checkpoint target;
            if (!Resolve(s.id, target)) {
                Fail("no playable checkpoint of this game has that id, number or name", now);
                return;
            }
            // At the boot, before the title task gave the menu host its title page: Uncharted 3's host gets the page the
            // title's start item opens, else its pause menu never opens in play (runtime_start.c, session_page).
            if (s.boot && runtime_start_menu_page(game, code, image) < 0) {
                Fail("the start item's main menu page is not where expected", now);
                return;
            }
            std::string message;
            (void)BbSaves::JumpResult(); // (an old result)
            if (!BbSaves::Jump(target, message)) {
                Fail(message, now);
                return;
            }
            {
                std::scoped_lock lock{s.mutex};
                s.target = "checkpoint #" + std::to_string(target.number) + " " + target.name;
            }
            std::printf("Start: jumping to %s (task %08x, chapter %d), practice mode\n", s.target.c_str(),
                        target.task, target.chapter);
            std::fflush(stdout);
            s.gameplay_ns.store(0);
            Enter(Phase::Loading, now);
            return;
        }
        const char* why = "";
        const int r = runtime_start_continue(game, code, image, 0, &why);
        if (r < 0) {
            Fail(why, now);
        } else if (r > 0) {
            std::printf("Start: the title's Continue made (%s)%s\n", why,
                        runtime_checkpoint_practice() ? ", practice mode" : "");
            std::fflush(stdout);
            s.gameplay_ns.store(0);
            Enter(Phase::Loading, now);
        } else if (Seconds(now - s.title_ns) > ContinueTry) {
            Fail("the title did not take the Continue", now);
        }
        return;
    }
    // Loading. Uncharted 1 sets up its trophies in its front end, which a start at the boot never enters: the start
    // makes that call itself (once; nothing when the front end made it: runtime_start.c).
    runtime_start_u1_trophies(game, code, image);
    if (s.kind == Kind::Checkpoint) {
        // (a jump the game refused: no load was made)
        const int r = BbSaves::JumpResult();
        if (r == -1) {
            Fail("the game has no such task", now);
            return;
        }
        if (r == -2) {
            Fail("checkpoint jumps are not supported in this release", now);
            return;
        }
    }
    if (!Covering() && !s.cover_off_logged) {
        s.cover_off_logged = true;
        std::printf("Start: the level shows (cover off) %.1f s after the %s\n", Seconds(now - s.phase_ns),
                    s.kind == Kind::Continue ? "Continue" : "jump");
        std::fflush(stdout);
    }
    if (GameplaySeconds() >= PlayFor) {
        std::printf("Start: in play %.1f s after the %s\n", Seconds(now - s.phase_ns),
                    s.kind == Kind::Continue ? "Continue" : "jump");
        std::fflush(stdout);
        Enter(Phase::Playing, now);
        runtime_start_release_title_level(0);
        return;
    }
    // No play yet. A load that goes on (file reads, pipelines, a busy game thread: a slow disk, a low-end PC, the
    // first load after a driver update) is waited for; one that stands still is not:
    // - a message of the game's on screen (a damaged save, a question): it waits for the player, who is given the
    //   controls and the picture at once;
    // - a direct Continue standing still DirectMax: the game did not take it, the title's items once;
    // - else no play LoadMax after the start while the load stands still, or LoadCap in any case: given up.
    const double still = StillSeconds(now), loading = Seconds(now - s.phase_ns);
    if (still > StallFor && runtime_menumouse_open()) {
        Fail("the game shows a message during the load: it is the player's to answer", now, false);
        return;
    }
    if ((s.kind == Kind::Continue || s.boot) && !s.title_route && still > DirectMax) {
        std::printf("Start: the %s's load stood still %.0f s: the title's items instead (fallback)\n",
                    s.boot ? "start at the boot" : "direct Continue", still);
        std::fflush(stdout);
        ToTitleRoute("no play after the start at the boot");
        Enter(Phase::Waiting, now);
        return;
    }
    if (loading > LoadMax && still > StallFor) {
        Fail("no play within 120 s", now);
    } else if (loading > LoadCap) {
        Fail("no play within 600 s", now, false);
    }
}

/// The pad thread: the start holds the controls (nothing pressed) until play begins, so the title and its menus
/// take no input meanwhile.
extern "C" int bbport_start_holds_input(void) {
    return BbStart::HoldsInput();
}
