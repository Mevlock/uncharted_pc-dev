/* The AudioOut queue level control (src/runtime_audio_level.h; review 2026-11-27b audio G1, G2): a simulated device
 * that pulls quanta from a queue fed one buffer per period. */
#include <assert.h>
#include <stdio.h>
#include "../src/runtime_audio_level.h"

#define QB 1024                 /* 256 frames, stereo S16 */
#define PERIOD 5333333ull       /* 256 frames at 48 kHz */

int main(void) {
    AudioLevel l = {0};
    uint64_t t = 1000000000ull;
    /* the first buffer: an empty queue is filled to the target, not counted as a run dry */
    AudioLevelStep s = audio_level_step(&l, 0, QB, PERIOD, t, 1);
    assert(s.pad_bytes == 2 * QB && !s.clear && l.target == 2 && l.raises == 0);
    /* sound still queued, if less than a buffer: nothing inserted (G1) */
    for (int i = 0; i < 5; ++i) {
        t += PERIOD;
        s = audio_level_step(&l, QB / 2, QB, PERIOD, t, 0);
        assert(s.pad_bytes == 0 && !s.clear);
    }
    /* a run dry in steady play: refilled, the target one buffer higher */
    t += PERIOD;
    s = audio_level_step(&l, 0, QB, PERIOD, t, 0);
    assert(l.target == 3 && s.pad_bytes == 3 * QB && l.raises == 1);
    /* the target stops at about 30 ms (5 buffers of 5.3 ms) */
    for (int i = 0; i < 10; ++i) { t += PERIOD; audio_level_step(&l, 0, QB, PERIOD, t, 0); }
    assert(l.target == audio_level_cap(PERIOD) && l.target == 5);
    /* 60 s without one: a buffer lower, then another 60 s for the next */
    t += AUDIO_LEVEL_CALM_NS;
    audio_level_step(&l, 6 * QB, QB, PERIOD, t, 0);
    assert(l.target == 4);
    t += PERIOD;
    audio_level_step(&l, 6 * QB, QB, PERIOD, t, 0);
    assert(l.target == 4);
    /* steering: a window whose trough is below the target shortens the periods, above target + 2 lengthens them */
    AudioLevel m = {0};
    for (int i = 0; i < AUDIO_LEVEL_WINDOW; ++i) audio_level_step(&m, QB, QB, PERIOD, t + i, 0);
    assert(m.adjust_ns < 0);
    for (int i = 0; i < AUDIO_LEVEL_WINDOW; ++i) audio_level_step(&m, 5 * QB, QB, PERIOD, t + i, 0);
    assert(m.adjust_ns > 0 && m.clears == 0);
    for (int i = 0; i < AUDIO_LEVEL_WINDOW; ++i) audio_level_step(&m, 3 * QB, QB, PERIOD, t + i, 0);
    assert(m.adjust_ns == 0);
    /* a backlog (the device stalled): dropped once the trough stayed above 60 ms for a window (G2) */
    const int backlog = 300 * QB / 5; /* about 300 ms */
    int cleared = 0;
    for (int i = 0; i < AUDIO_LEVEL_WINDOW; ++i) {
        s = audio_level_step(&m, backlog, QB, PERIOD, t + i, 0);
        cleared += s.clear;
    }
    assert(cleared == 1 && s.clear && s.pad_bytes == m.target * QB && m.adjust_ns == 0);
    /* 11 buffers (58.7 ms) is not a backlog yet */
    for (int i = 0; i < AUDIO_LEVEL_WINDOW; ++i) assert(!audio_level_step(&m, 11 * QB, QB, PERIOD, t + i, 0).clear);

    /* a device pulling 10 ms quanta (480 frames) from a steady producer: no run dry, the trough settles at the target
       and the latency stays at two buffers */
    AudioLevel d = {0};
    int queued = 0, dry = 0;
    uint64_t now = 0, next_pull = 0, deadline = 0;
    const int quantum = 480 * 4;
    for (int i = 0; i < 20000; ++i) {
        while (next_pull <= now) { queued -= quantum; if (queued < 0) queued = 0; next_pull += 10000000ull; }
        s = audio_level_step(&d, queued, QB, PERIOD, now, i == 0);
        if (s.clear) queued = 0;
        if (i > 0 && queued == 0) ++dry;
        queued += s.pad_bytes + QB;
        deadline += PERIOD + (uint64_t)d.adjust_ns;
        now = deadline;
    }
    assert(dry == 0 && d.target == 2 && d.clears == 0);
    printf("audio level test: ok\n");
    return 0;
}
