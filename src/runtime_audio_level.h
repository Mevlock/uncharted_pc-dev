/* The queue level of an AudioOut port (runtime_audio.c), on its own so tests/test_audio_level.c can run it.
 *
 * The device drains a port's SDL stream in quanta (10 ms on WASAPI, 21 ms on PipeWire), so the queue is a sawtooth: its
 * lowest level over a window of 32 buffers (the trough, measured before each buffer goes in) is what is steered, to a
 * target of `target` buffers, by making the port's periods 1/32 longer or shorter (about 3%, which also takes up the
 * device's clock drift).
 *  - Silence goes in only when the queue is empty: the device has run dry and played silence already, and the cushion
 *    is built again at once. While some sound is still queued nothing is inserted (an early pad put a gap of its own
 *    in front of the next buffer: review 2026-11-27b audio G1).
 *  - A run dry in steady play (not the first buffer or the one after a stall of the game's thread) raises the target
 *    by one buffer, up to about 30 ms; 60 s without one lowers it again. The latency stays at two buffers where the
 *    sound never runs dry.
 *  - A backlog (the trough above max(8 buffers, 60 ms) for a whole window: the device stopped pulling for a while, a
 *    default device switch or a Bluetooth reconnect) is dropped at once instead of draining at 3% (G2). */
#pragma once
#include <stdint.h>

#define AUDIO_LEVEL_WINDOW 32
#define AUDIO_LEVEL_CALM_NS 60000000000ull /* 60 s without a run dry: the target goes down a buffer */

typedef struct {
    int target;              /* the trough wanted, in buffers (2 .. audio_level_cap) */
    int window_min, window_count;
    int64_t adjust_ns;       /* added to the pacing port's deadline for each buffer */
    uint64_t calm_since_ns;  /* the last run dry or target change */
    unsigned pads, clears, raises;
} AudioLevel;

typedef struct {
    int clear;     /* drop what is queued first */
    int pad_bytes; /* then this much silence before the buffer */
} AudioLevelStep;

/* The highest target: about 30 ms (5 buffers of 256 frames), at least 2 buffers. */
static inline int audio_level_cap(uint64_t period_ns) {
    const int cap = period_ns ? (int)(30000000ull / period_ns) : 2;
    return cap < 2 ? 2 : cap;
}

/* One buffer of `qb` bytes is about to be queued on a stream holding `queued` bytes. `fresh`: the first buffer, or the
 * first after the game's output stopped for a while (the queue ran dry because nothing came, not because of a late
 * buffer). */
static inline AudioLevelStep audio_level_step(AudioLevel *l, int queued, int qb, uint64_t period_ns, uint64_t now_ns,
                                              int fresh) {
    AudioLevelStep step = {0, 0};
    if (l->target < 2) {
        l->target = 2;
        l->calm_since_ns = now_ns;
    }
    if (queued <= 0) {
        if (!fresh) {
            if (l->target < audio_level_cap(period_ns)) {
                ++l->target;
                ++l->raises;
            }
            l->calm_since_ns = now_ns;
        }
        step.pad_bytes = l->target * qb;
        queued = step.pad_bytes;
        ++l->pads;
    } else if (l->target > 2 && now_ns - l->calm_since_ns >= AUDIO_LEVEL_CALM_NS) {
        --l->target;
        l->calm_since_ns = now_ns;
    }
    const int low = l->target * qb;
    if (!l->window_count || queued < l->window_min) l->window_min = queued;
    if (++l->window_count == AUDIO_LEVEL_WINDOW) {
        const int64_t step_ns = (int64_t)(period_ns / 32);
        int ceiling = 8 * qb;
        const int ms60 = period_ns ? (int)((int64_t)qb * 60000000 / (int64_t)period_ns) : 0;
        if (ceiling < ms60) ceiling = ms60;
        if (ceiling < low + 4 * qb) ceiling = low + 4 * qb;
        if (l->window_min > ceiling) {
            step.clear = 1;
            step.pad_bytes = low;
            ++l->clears;
            l->adjust_ns = 0;
        } else {
            l->adjust_ns = l->window_min > low + 2 * qb ? step_ns : l->window_min < low ? -step_ns : 0;
        }
        l->window_count = 0;
    }
    return step;
}
