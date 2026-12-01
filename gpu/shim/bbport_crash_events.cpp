// SPDX-License-Identifier: GPL-2.0-or-later
// bbport: the rare events of the last minutes, printed in the device-lost report with how long before
// the loss each was (vk_semaphore.cpp DeviceLost): swapchain remakes, saves, guest unmaps that freed
// textures, texture evictions, upscaler and frame-generation contexts made, arena give-backs, overlay
// texture uploads. A crash after one of them is then visible in the player's log. Log-only: nothing
// changes what the game does. The same event again within a second counts on its entry (x N) and
// keeps its latest values, so a burst (an eviction pass) takes one entry.
#include <chrono>
#include <cstdio>
#include <mutex>

namespace {
struct Event {
    const char* what; // a string literal: the event, a printf format for its two values (%llu / %llx)
    unsigned long long a, b;
    unsigned count;
    long long first_ns, last_ns;
};
constexpr unsigned Size = 64;
std::mutex event_mutex;
Event events[Size];
unsigned next_event = 0, stored = 0;

long long NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
} // namespace

extern "C" void bb_crash_event(const char* what, unsigned long long a, unsigned long long b) {
    const long long now = NowNs();
    std::scoped_lock lk{event_mutex};
    if (stored) {
        Event& last = events[(next_event + Size - 1) % Size];
        if (last.what == what && now - last.last_ns < 1'000'000'000LL) {
            ++last.count;
            last.a = a;
            last.b = b;
            last.last_ns = now;
            return;
        }
    }
    events[next_event] = {what, a, b, 1, now, now};
    next_event = (next_event + 1) % Size;
    stored += stored < Size;
}

// The report's lines, oldest first; try_lock: a thread that died holding the lock leaves the list out.
void BbCrashEventsPrint() {
    std::unique_lock lk{event_mutex, std::try_to_lock};
    if (!lk.owns_lock()) {
        std::printf("GPU crash: recent events: (list busy)\n");
        return;
    }
    const long long now = NowNs();
    std::printf("GPU crash: recent events (%u; seconds before the loss):\n", stored);
    for (unsigned i = 0; i < stored; ++i) {
        const Event& e = events[(next_event + Size - stored + i) % Size];
        std::printf("GPU crash:   -%.1f s ", (now - e.last_ns) / 1e9);
        std::printf(e.what, e.a, e.b); // (each event's label is its own format: string literals only)
        if (e.count > 1) {
            std::printf(" (x%u since -%.1f s)", e.count, (now - e.first_ns) / 1e9);
        }
        std::printf("\n");
    }
}
