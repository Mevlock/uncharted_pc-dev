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
#include <imgui.h>

#include "bbport_i18n.h"
#include "bbport_menu_rows.h"
#include "bbport_overlay.h"
#include "bbport_saves.h"

extern "C" {
volatile extern int runtime_title_shown; // runtime_menumouse.c: a game menu showed (the title, after the boot)
int runtime_savedata_mounted(void);      // runtime_savedata.c
int runtime_checkpoint_practice(void);   // runtime_checkpoint.c
/// runtime_start.c: the game's own Continue, at the title, on the game's thread: 1 made, 0 not yet (the title is
/// not ready for it), -1 not in this release (`why` says).
int runtime_start_continue(int game, int code, uint64_t image, const char** why);
void runtime_start_use_title_route(void); // runtime_start.c: the title's items from here on (the fallback)
}

namespace BbStart {
namespace {

using BbI18n::T;

constexpr double TitleWait = 1.0;     ///< the title up (and the shaders ready) this long, then the start
constexpr double WaitMax = 300.0;     ///< for the title (a cold driver cache rebuilds on the page first)
constexpr double LoadMax = 120.0;     ///< the jump or Continue to play
constexpr double ContinueTry = 20.0;  ///< the title not taking the Continue this long: given up
constexpr double PlayFor = 2.0;       ///< gameplay frames in a row: play began
constexpr double DirectMax = 30.0;    ///< the direct Continue load to play: else the title's items once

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
    bool title_route = false; ///< the Continue fell back to the title's items
};
Start s;

void Enter(Phase p, s64 now) {
    s.phase_ns = now;
    s.phase.store(p, std::memory_order_release);
}

void Fail(std::string why, s64 now) {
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
    } else if (const char* id = std::getenv("BB_START_CHECKPOINT"); id && id[0]) {
        s.kind = Kind::Checkpoint;
        s.id = id;
    } else if (const char* cont = std::getenv("BB_START_CONTINUE"); cont && cont[0] == '1') {
        s.kind = Kind::Continue;
    }
    if (s.kind == Kind::None) {
        return;
    }
    s.target = s.kind == Kind::Continue ? "Continue" : "checkpoint " + s.id;
    std::printf("Start: straight into play: %s (when the title is up)\n", s.target.c_str());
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

void SceneFrame(bool gameplay) {
    if (!gameplay) {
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
    const Phase p = Current();
    return p == Phase::Waiting || p == Phase::Loading;
}

void Draw(float scale, ImFont* game_font) {
    if (!Covering()) {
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

// ---- the game's thread (runtime_checkpoint.c: the menu manager's frame hook, before the jump it may ask for) ------
extern "C" void bbport_start_game_frame(int game, int code, uint64_t image) {
    using namespace BbStart;
    if (!s.read) {
        ReadRequest();
    }
    const Phase phase = Current();
    if (phase == Phase::Off || phase == Phase::Playing || phase == Phase::Failed) {
        return;
    }
    const s64 now = NowNs();
    if (!s.first_ns) {
        s.first_ns = now;
    }
    if (phase == Phase::Waiting) {
        if (!runtime_title_shown || !BbOverlay::PreparationFinished()) {
            if (Seconds(now - s.first_ns) > WaitMax) {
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
        if (s.kind == Kind::Checkpoint) {
            BbSaves::Checkpoint target;
            if (!Resolve(s.id, target)) {
                Fail("no playable checkpoint of this game has that id, number or name", now);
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
        const int r = runtime_start_continue(game, code, image, &why);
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
    // Loading
    if (s.kind == Kind::Checkpoint) {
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
    if (s.kind == Kind::Continue && !s.title_route && Seconds(now - s.phase_ns) > DirectMax &&
        GameplaySeconds() < PlayFor) {
        std::printf("Start: no play %.0f s after the direct Continue load: the title's items instead (fallback)\n",
                    DirectMax);
        std::fflush(stdout);
        s.title_route = true;
        runtime_start_use_title_route();
        s.title_ns = 0;
        Enter(Phase::Waiting, now);
        return;
    }
    if (GameplaySeconds() >= PlayFor) {
        std::printf("Start: in play %.1f s after the %s\n", Seconds(now - s.phase_ns),
                    s.kind == Kind::Continue ? "Continue" : "jump");
        std::fflush(stdout);
        Enter(Phase::Playing, now);
    } else if (Seconds(now - s.phase_ns) > LoadMax) {
        Fail("no play within 120 s", now);
    }
}

/// The pad thread: the start holds the controls (nothing pressed) until play begins, so the title and its menus
/// take no input meanwhile.
extern "C" int bbport_start_holds_input(void) {
    return BbStart::Covering();
}
