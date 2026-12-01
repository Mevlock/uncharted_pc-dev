/* Sun shadow quality (BB_SUN_SHADOWS=high, the launcher's "Sun shadows: High"; off by default).
 *
 * Uncharted 1, 2 and 3 share one renderer here (versions 1.00 and 1.02, the same programs in every
 * region). It draws the sun's shadows into four cascades of 2048x2048 (a 16-bit depth array). The
 * size is one pair of numbers the renderer's setup stores (width, height at +0x688c / +0x6890 of
 * the renderer) and everything else reads from there: the depth array it creates, the cascades'
 * fit and their snap to whole texels, the scissors, the 1/size and size constants of the shadow
 * shaders. The setup also knows a second size itself (8192x8192, behind a developer flag), so the
 * code is written for other sizes. "High" stores 4096x4096 instead: each shadow texel covers a
 * quarter of the area, edges get finer steps. The cascades' distances, the depth offsets and the
 * blur settings stay the game's (the offsets are in depth units, not texels).
 *
 * Memory: the array comes from the game's render target heap (memory table entry 0x85), which is
 * sized to fit at 1920x1080: 4 x 4096x4096 x 2 bytes is 128 MiB instead of 32, plus the larger
 * hierarchical-depth (HTILE) blocks, so the heap gets 104 MiB more. Where the render resolution
 * patch sizes the heaps (runtime_ultrawide.c, above 1920x1080) it adds this amount itself;
 * otherwise the heap and the GPU context's total grow here. On the PC side the array is 96 MiB
 * more video memory; the launcher leaves the option off on small cards.
 *
 * The code is recognised by its bytes, once; anything else is left as it is (logged).
 *
 * The cascades' distances (BB_SUN_SHADOW_CASCADES=game, four, tight or three fractions; BB_SUN_SHADOWS=high
 * comes with "tight", the game's own otherwise). The cascades are fitted every frame: they end at fixed
 * fractions of the level's sun shadow distance (the level's value, at most the camera's far
 * distance): 2/16, 4/16, 9/16 and 16/16, the numbers 2, 4, 9, 16 being constants in the code (in
 * Uncharted 3 the first ends at 9 m at most). A cascade's texels are as large as its far end is
 * wide, so the first two reach further than they need: "tight" ends them at 0.064, 0.16 and 0.4
 * of the distance (each 2.5 times the one before), which puts more texels on the shadows near the
 * camera and, with "high", leaves no distance with fewer texels than the game's own layout at
 * 2048. Only the four constants change (the first of them is then read from the code's own table
 * instead of a shared 2.0). Levels that set their own distances, or ask for fewer than four
 * cascades: "four" and "tight", at the fit's start (below).
 *
 * The filter (BB_SUN_SHADOW_FILTER, to compare; off by default). The shadow pass already uses the
 * renderer's best filter in all three games: 16 compares (four gathers) weighted like a bilinear
 * 3x3, and a fade between neighbouring cascades (the settings "new filter", "cascade fadeout" and
 * "weighted filter" are all on, set by the settings' setup). box: the weights off; nofade: the fade
 * off; old: the older filter. Versions 1.02 only (1.00 stores these settings differently).
 *
 * BB_SUN_SHADOW_LOG=1 (on with other cascade distances unless 0): the log gets the distances the
 * cascades end at whenever they change (read at the start of the fit, the values of the frame
 * before). What a level asks for and what it gets is logged once per level with "four"/"tight". */
#include "runtime.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SUN_SHADOW_SIZE 4096u
/* (4096^2 - 2048^2) x 2 bytes x 4 cascades = 96 MiB, HTILE 4 x (1 MiB - 256 KiB) = 3 MiB, and
 * room for the allocations' alignment; whole 2 MiB, the unit the game's areas are made of. */
#define SUN_SHADOW_EXTRA (104ull << 20)

static int64_t site = -2;  /* the setup's movabs (offset in the code); -1: not there; -2: not looked for */
static int heap_state;     /* 1: the render target heap has the room; -1: it could not be grown */

static int wanted(void) {
    const char *env = getenv("BB_SUN_SHADOWS");
    return env && (!strcmp(env, "high") || !strcmp(env, "4096") || !strcmp(env, "high+"));
}

/* BB_SUN_SHADOW_CASCADES: game (the default), four, tight, or three fractions for the table (in f;
 * tight has its own); -1 for a value that is not known. */
enum { CASCADES_GAME, CASCADES_FOUR, CASCADES_TIGHT, CASCADES_FRACTIONS };
static int cascade_mode(float f[3]) {
    const char *env = getenv("BB_SUN_SHADOW_CASCADES");
    if (!env || !*env) {
        const char *preset = getenv("BB_SUN_SHADOWS");
        /* (High comes with the tight cascades: its detail where the shadows are seen; a test can still ask for
         * BB_SUN_SHADOW_CASCADES=game) */
        env = preset && (!strcmp(preset, "high") || !strcmp(preset, "4096") || !strcmp(preset, "high+")) ? "tight" : "game";
    }
    if (!strcmp(env, "game")) return CASCADES_GAME;
    if (!strcmp(env, "four")) return CASCADES_FOUR;
    if (!strcmp(env, "tight")) {
        f[0] = 0.064f, f[1] = 0.16f, f[2] = 0.4f;
        return CASCADES_TIGHT;
    }
    char tail = 0;
    if (sscanf(env, "%f,%f,%f%c", &f[0], &f[1], &f[2], &tail) != 3) return -1;
    return f[0] >= 0.01f && f[0] < f[1] && f[1] < f[2] && f[2] <= 0.95f ? CASCADES_FRACTIONS : -1;
}

/* The fit's own distances at code + i: movabs reg, {2.0, 4.0}; mov [cascades + 0xb8], reg;
 * movabs reg, {9.0, 16.0}; mov [cascades + 0xc0], reg; ...; vmovss xmm1, [rip + a 2.0] (the first
 * cascade's factor: the table's own 2.0 is stored and never read). Returns the load's offset from
 * i (0: not this code) and the second movabs' in *second. */
static int match_fit(const uint8_t *code, uint64_t size, uint64_t i, int *second) {
    static const uint8_t first[8] = {0, 0, 0, 0x40, 0, 0, 0x80, 0x40}, last[8] = {0, 0, 0x10, 0x41, 0, 0, 0x80, 0x41};
    static const uint8_t field1[4] = {0xb8, 0, 0, 0}, field2[4] = {0xc0, 0, 0, 0};
    const uint8_t *q = code + i;
    if (i + 0xa0 > size || q[0] != 0x48 || (q[1] & 0xf8) != 0xb8 || memcmp(q + 2, first, 8)) return 0;
    int at = 0;
    for (int k = 17; k <= 18 && !at; ++k) /* the store is 7 bytes, 8 with r12 as the base */
        if (q[k] == 0x48 && q[k + 1] == q[1] && !memcmp(q + k + 2, last, 8) && !memcmp(q + k - 4, field1, 4) &&
            !memcmp(q + 2 * k - 4, field2, 4))
            at = k;
    if (!at) return 0;
    int load = 0, loads = 0;
    for (int k = 2 * at; k + 8 <= 0xa0; ++k) {
        if (q[k] != 0xc5 || q[k + 1] != 0xfa || q[k + 2] != 0x10 || q[k + 3] != 0x0d) continue;
        int32_t rel;
        memcpy(&rel, q + k + 4, 4);
        const int64_t target = (int64_t)i + k + 8 + rel;
        float value;
        if (target < 0 || (uint64_t)target + 4 > size) continue;
        memcpy(&value, code + target, 4);
        if (value != 2.0f) continue;
        load = k;
        ++loads;
    }
    if (loads != 1) return 0;
    *second = at;
    return load;
}

static void patch_cascades(uint8_t *code, uint64_t size) {
    float f[3];
    const int asked = cascade_mode(f);
    if (asked < 0) {
        printf("Sun shadows: BB_SUN_SHADOW_CASCADES=%s is not known (game, four, tight, or three rising fractions of the "
               "sun shadow distance like 0.064,0.16,0.4): the game's distances stay\n",
               getenv("BB_SUN_SHADOW_CASCADES"));
        return;
    }
    if (asked != CASCADES_TIGHT && asked != CASCADES_FRACTIONS) return;
    uint64_t table_at = 0;
    int found = 0, load = 0, second = 0;
    for (uint64_t i = 0; i + 0xa0 < size; ++i) {
        int at = 0;
        const int l = code[i] == 0x48 ? match_fit(code, size, i, &at) : 0;
        if (!l) continue;
        table_at = i, load = l, second = at;
        ++found;
    }
    if (found != 1) {
        printf("Sun shadows: the cascade distances were not found in this program (%d sites): the game's stay\n", found);
        return;
    }
    const float table[4] = {16.0f * f[0], 16.0f * f[1], 16.0f * f[2], 16.0f};
    memcpy(code + table_at + 2, table, 8);
    memcpy(code + table_at + second + 2, table + 2, 8);
    const int32_t rel = 2 - (load + 8); /* the table's first number, from the end of the load */
    memcpy(code + table_at + load + 4, &rel, 4);
    printf("Sun shadows: cascades end at %.3g, %.3g, %.3g of the sun shadow distance instead of 0.125, 0.25, 0.5625 in "
           "levels without distances of their own (table at %#llx)\n",
           (double)f[0], (double)f[1], (double)f[2], (unsigned long long)table_at);
}

/* The settings' setup: mov byte [rbx + 0x83c], 1 (new filter); [rbx + 0x83d], 1 (cascade fadeout);
 * [rbx + 0x83e], 1 (weighted filter); mov dword [rbx + 0x83f], 0; mov dword [rbx + 0x844], 0.9. */
static void patch_filter(uint8_t *code, uint64_t size) {
    static const uint8_t setup[41] = {0xc6, 0x83, 0x3c, 0x08, 0,    0,    1,    0xc6, 0x83, 0x3d, 0x08, 0,    0,    1,
                                      0xc6, 0x83, 0x3e, 0x08, 0,    0,    1,    0xc7, 0x83, 0x3f, 0x08, 0,    0,    0,
                                      0,    0,    0,    0xc7, 0x83, 0x44, 0x08, 0,    0,    0x66, 0x66, 0x66, 0x3f};
    const char *env = getenv("BB_SUN_SHADOW_FILTER");
    if (!env || !*env || !strcmp(env, "game")) return;
    const int flag = !strcmp(env, "box") ? 2 : !strcmp(env, "nofade") ? 1 : !strcmp(env, "old") ? 0 : -1;
    if (flag < 0) {
        printf("Sun shadows: BB_SUN_SHADOW_FILTER=%s is not known (game, box, nofade, old): the game's filter stays\n", env);
        return;
    }
    uint64_t at = 0;
    int found = 0;
    for (uint64_t i = 0; i + sizeof(setup) < size; ++i)
        if (code[i] == 0xc6 && !memcmp(code + i, setup, sizeof(setup))) {
            at = i;
            ++found;
        }
    if (found != 1) {
        printf("Sun shadows: the filter settings were not found in this program (%d sites; versions 1.02 only): the "
               "game's filter stays\n",
               found);
        return;
    }
    code[at + 7 * (uint64_t)flag + 6] = 0;
    printf("Sun shadows: filter %s (%s off; settings at %#llx)\n", env,
           flag == 2 ? "the weights" : flag == 1 ? "the fade between cascades" : "the new filter", (unsigned long long)at);
}

/* The level's own cascades (the fit's start; rdi: the sun's cascades, the level's light settings
 * at +0x10 of the fourth argument in 1.02, of the second in 1.00). The fit reads from the level,
 * every frame: the number of cascades, whether the level sets the distances itself, its four
 * distances and four depth offsets (one block of 0x28 bytes: +0x18c in Uncharted 3, +0x214 in 2,
 * +0x1f4 in 1); nothing else in the renderer reads the first three, the rest works from the
 * cascades' own count. Many levels set their own distances and ask for three cascades only
 * (Uncharted 3's market: 9, 24 and 60 m), which leaves the fourth layer of the shadow array unused
 * and the table above without effect.
 *
 * "four" (and "tight"): a level that asks for fewer than four gets four. The level's own borders
 * stay where its makers put them; a spare cascade splits the range that needs it most, the one
 * whose far end is the most times its near end (the first range counted from 2 m, about the nearest
 * ground the camera sees), and takes that range's depth offset. A level on the game's fractions
 * just gets the count. "tight" also pulls a level's own first three ends in to those of an even
 * split between 2 m and the far end (each end the same factor after the one before), never out.
 * Uncharted 3 ends a level's last cascade at the sun shadow distance whatever the level says.
 *
 * What is written is remembered: values that differ from it are the level's new ones. */
#define NEAREST 2.0f
typedef struct {
    uint32_t count, own;
    float ends[4], offsets[4];
} LevelCascades;
static int resplit;        /* 1: four, 2: tight */
static int log_distances;  /* BB_SUN_SHADOW_LOG */
static int level_in_rcx;   /* 1.02: the fourth argument */
static uint32_t level_field;
static int last_is_distance; /* Uncharted 3: the sun shadow distance in place of a level's own last end */

static int sane(float v) { return v > 0.0f && v < 100000.0f; }

static int list(char *text, size_t size, const float *v, uint32_t count) {
    int used = 0;
    for (uint32_t i = 0; i < count && i < 4; ++i)
        used += snprintf(text + used, size - (size_t)used, "%s%.1f", i ? ", " : "", (double)v[i]);
    return used;
}

/* What the fit is to read instead of the level's `given` values; `far_end`: where the last cascade
 * ended in the frame before (the sun shadow distance). Values that are not a level's (a count out
 * of range, a flag that is not 0 or 1, distances that do not rise, offsets that are no numbers)
 * are left exactly as they are. */
static LevelCascades remake(const LevelCascades *given, float far_end) {
    LevelCascades used = *given;
    if (given->count < 1 || given->count > 8 || given->own > 1) return used;
    const uint32_t count = given->count < 4 ? given->count : 4;
    for (int i = 0; i < 4; ++i)
        if (!(fabsf(given->offsets[i]) < 1000.0f)) return used;
    if (!given->own) {
        used.count = 4 > given->count ? 4 : given->count;
        return used;
    }
    /* The ends as the game takes them. Uncharted 3 puts the sun shadow distance in place of the
     * level's last one (which can be anything: the title's level has 4, 80, 16 for three cascades
     * and ends them at 4, 80 and 120 m); until that distance is known the last range is left out. */
    float ends[4];
    uint32_t from[4]; /* the level's cascade a range was part of: its depth offset */
    for (uint32_t i = 0; i < count; ++i) ends[i] = given->ends[i], from[i] = i;
    int last_known = 1;
    if (last_is_distance) {
        last_known = sane(far_end) && (count < 2 || far_end > ends[count - 2]);
        if (last_known) ends[count - 1] = far_end;
    }
    for (uint32_t i = 0; i < count - (last_known ? 0 : 1); ++i)
        if (!sane(ends[i]) || (i && ends[i] <= ends[i - 1])) return used;
    /* A spare cascade splits the range whose far end is the most times its near end (the first
     * range starts at 2 m), at the point with the same ratio to both ends; ranges under 1.44 stay. */
    uint32_t n = count;
    while (n < 4) {
        int best = -1;
        float best_ratio = 1.44f;
        for (uint32_t i = 0; i < n - (last_known ? 0 : 1); ++i) {
            const float ratio = ends[i] / (i ? ends[i - 1] : NEAREST);
            if (ratio > best_ratio) best = (int)i, best_ratio = ratio;
        }
        if (best < 0) break;
        for (int i = (int)n; i > best; --i) ends[i] = ends[i - 1], from[i] = from[i - 1];
        ends[best] = sqrtf((best ? ends[best - 1] : NEAREST) * ends[best + 1]);
        ++n;
    }
    /* "tight": the first three ends no further out than an even split between 2 m and the far end. */
    if (resplit == 2 && n == 4 && last_known)
        for (int i = 0; i < 3; ++i) {
            const float even = NEAREST * powf(ends[3] / NEAREST, (float)(i + 1) / 4.0f);
            if (even < ends[i]) ends[i] = even;
        }
    used.count = n > given->count ? n : given->count;
    for (uint32_t i = 0; i < n; ++i) {
        used.ends[i] = ends[i];
        used.offsets[i] = given->offsets[from[i]];
    }
    if (last_is_distance) used.ends[n - 1] = given->ends[count - 1]; /* the game replaces it, as before */
    return used;
}

/* The distances of `count` cascades as text; Uncharted 3's last one is the sun shadow distance. */
static void list_own(char *text, size_t size, const float *v, uint32_t count) {
    if (count > 4) count = 4;
    if (!last_is_distance) {
        const int used = list(text, size, v, count);
        snprintf(text + used, size - (size_t)used, " m");
        return;
    }
    const int used = list(text, size, v, count - 1);
    snprintf(text + used, size - (size_t)used, "%sthe sun shadow distance", count > 1 ? " m and " : "");
}

static void level_cascades(uint64_t cascades, uint64_t argument) {
    static LevelCascades given, written, said, said_used;
    static int have, lines;
    if (!argument) return;
    uint64_t level;
    memcpy(&level, (const void *)(uintptr_t)(argument + 0x10), 8);
    if (!level) return;
    uint8_t *fields = (uint8_t *)(uintptr_t)(level + level_field);
    LevelCascades now;
    memcpy(&now, fields, sizeof(now));
    if (!have || now.count != written.count || now.own != written.own || memcmp(now.ends, written.ends, sizeof(now.ends))) {
        given.count = now.count, given.own = now.own;
        memcpy(given.ends, now.ends, sizeof(given.ends));
    }
    /* The depth offsets one by one (the level's loader also writes single ones): a slot that no longer
     * holds what was written holds the level's value for the cascade of that number. */
    for (int i = 0; i < 4; ++i)
        if (!have || memcmp(&now.offsets[i], &written.offsets[i], 4)) given.offsets[i] = now.offsets[i];
    have = 1;
    float far_end;
    memcpy(&far_end, (const void *)(uintptr_t)(cascades + 0x120), 4);
    const LevelCascades used = remake(&given, far_end);
    if (memcmp(&used, &now, sizeof(used))) memcpy(fields, &used, sizeof(used));
    written = used;
    if (lines < 100 && (memcmp(&given, &said, 0x18) || memcmp(&used, &said_used, 0x18))) {
        said = given, said_used = used;
        ++lines;
        char asked[96] = "the game's fractions of the sun shadow distance", made[96] = "the same";
        if (given.own == 1) list_own(asked, sizeof(asked), given.ends, given.count);
        if (used.own == 1 && (used.count != given.count || memcmp(used.ends, given.ends, sizeof(used.ends))))
            list_own(made, sizeof(made), used.ends, used.count);
        else if (used.count != given.count)
            snprintf(made, sizeof(made), "the fractions");
        printf("Sun shadows: the level asks for %u cascade(s) ending at %s: using %u ending at %s\n", given.count, asked,
               used.count, made);
        fflush(stdout);
    }
}

/* BB_SUN_SHADOW_LOG: at the start of the fit (rdi: the sun's cascades; +0xb0 their number, +0xb4
 * where the first starts and where each ends, as the frame before left them). */
static void log_cascades(uint64_t rdi) {
    static float said[5];
    static uint32_t said_count, lines;
    uint32_t count;
    float ends[5];
    memcpy(&count, (const void *)(uintptr_t)(rdi + 0xb0), 4);
    if (count < 1 || count > 4 || lines >= 200) return;
    memcpy(ends, (const void *)(uintptr_t)(rdi + 0xb4), sizeof(ends));
    int changed = count != said_count;
    for (uint32_t i = 0; i <= count; ++i) {
        if (!sane(ends[i]) || (i && ends[i] <= ends[i - 1])) return;
        if (fabsf(ends[i] - said[i]) > 0.03f * ends[i]) changed = 1;
    }
    if (!changed) return;
    said_count = count;
    memcpy(said, ends, sizeof(said));
    ++lines;
    char text[96];
    list(text, sizeof(text), ends + 1, count);
    printf("Sun shadows: %u cascades end at %s m (the first starts at %.2f m)\n", count, text, (double)ends[0]);
    fflush(stdout);
}

static void __attribute__((ms_abi)) fit_start(uint64_t rdi, uint64_t rsi, uint64_t image, uint64_t r14, const uint64_t *regs) {
    (void)image, (void)r14;
    if (log_distances) log_cascades(rdi);
    if (resplit) level_cascades(rdi, level_in_rcx ? regs[6] : rsi);
}

/* The fit's start: the function around the distances' table (push rbp; mov rbp, rsp; push r15
 * moved; then push r14, r13, r12, rbx; sub rsp: a 32-bit size in 1.02 (five arguments), 0x18 in
 * 1.00 (two)), and in its first lines the level's number of cascades (mov reg, [level + field];
 * ... cmp reg, 5). */
static RuntimeGuestCallback fit_site;
static int fit_sites;
void runtime_sunshadow_prepare(unsigned char *code, uint64_t size) {
    static const uint8_t entry[13] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53};
    static const uint32_t fields[3] = {0x18c, 0x214, 0x1f4};
    const char *env = getenv("BB_SUN_SHADOW_LOG");
    float f[3];
    const int mode = cascade_mode(f);
    resplit = mode == CASCADES_FOUR ? 1 : mode == CASCADES_TIGHT ? 2 : 0;
    log_distances = env && *env ? env[0] == '1' : mode > 0;
    if (!resplit && !log_distances) return;
    uint64_t table = 0;
    int found = 0, second;
    for (uint64_t i = 0; i + 0xa0 < size; ++i)
        if (code[i] == 0x48 && match_fit(code, size, i, &second)) {
            table = i;
            ++found;
        }
    uint64_t start = 0;
    if (found == 1)
        for (uint64_t back = table & ~(uint64_t)15; back && table - back < 0x400 && !start; back -= 16)
            if (!memcmp(code + back, entry, sizeof(entry))) start = back;
    int reads = 0;
    if (start) {
        const uint8_t *q = code + start;
        level_in_rcx = q[13] == 0x48 && q[14] == 0x81 && q[15] == 0xec;
        if (!level_in_rcx && !(q[13] == 0x48 && q[14] == 0x83 && q[15] == 0xec)) start = 0;
        for (int k = 16; start && k < 0x90; ++k) {
            uint32_t field;
            memcpy(&field, q + k, 4);
            if (field != fields[0] && field != fields[1] && field != fields[2]) continue;
            int compared = 0;
            for (int c = k + 4; c < k + 16; ++c)
                if (q[c] == 0x83 && (q[c + 1] & 0xf8) == 0xf8 && q[c + 2] == 5) compared = 1;
            if (!compared) continue;
            level_field = field;
            last_is_distance = field == fields[0];
            ++reads;
        }
    }
    if (!start || reads != 1) {
        printf("Sun shadows: the cascade fit was not found in this program (%d tables, %d reads of the level's count): "
               "the levels' own cascades stay, no distances in the log\n",
               found, reads);
        resplit = log_distances = 0;
        return;
    }
    if (resplit)
        printf("Sun shadows: levels with fewer than four cascades get four%s (the level's settings +%#x, fit at %#llx)\n",
               resplit == 2 ? ", levels' own distances pulled in to an even split" : "", level_field,
               (unsigned long long)start);
    fit_site = (RuntimeGuestCallback){"Sun shadow cascades (the fit's start)", start, entry, sizeof(entry), 6, fit_start, NULL};
    fit_sites = 1;
}

const RuntimeGuestCallback *runtime_sunshadow_callbacks(size_t *count) {
    *count = (size_t)fit_sites;
    return &fit_site;
}

/* movabs rax, 0x800'00000800; mov [reg + 0x688c], rax; mov dword [reg + 0x6894], 0x400;
 * lea rax, [rip + render settings]; cmp byte [rax + 0x4d0], 0; je; mov al, [rax + 0x4eb];
 * test al, al; jne; movabs rax, 0x2000'00002000; mov [reg + 0x688c], rax
 * (reg: r13 in 1.00, r15 in 1.02). */
static int match_setup(const uint8_t *q) {
    static const uint8_t first[12] = {0x48, 0xb8, 0x00, 0x08, 0, 0, 0x00, 0x08, 0, 0, 0x49, 0x89};
    static const uint8_t field[4] = {0x8c, 0x68, 0, 0};
    static const uint8_t local[10] = {0x41, 0xc7, 0, 0x94, 0x68, 0, 0, 0x00, 0x04, 0};
    static const uint8_t flag[7] = {0x80, 0xb8, 0xd0, 0x04, 0, 0, 0};
    static const uint8_t other[20] = {0x74, 0x26, 0x8a, 0x80, 0xeb, 0x04, 0,    0,    0x84, 0xc0,
                                      0x75, 0x1c, 0x48, 0xb8, 0x00, 0x20, 0,    0,    0x00, 0x20};
    if (memcmp(q, first, sizeof(first))) return 0;
    const uint8_t reg = q[12];
    if (reg != 0x85 && reg != 0x87) return 0;
    if (memcmp(q + 13, field, 4)) return 0;
    if (q[17] != local[0] || q[18] != local[1] || q[19] != reg || memcmp(q + 20, local + 3, 7) || q[27] != 0) return 0;
    if (q[28] != 0x48 || q[29] != 0x8d || q[30] != 0x05) return 0;
    if (memcmp(q + 35, flag, sizeof(flag))) return 0;
    if (memcmp(q + 42, other, sizeof(other)) || q[62] || q[63]) return 0;
    return q[64] == 0x49 && q[65] == 0x89 && q[66] == reg && !memcmp(q + 67, field, 4);
}

/* BB_SUN_SHADOWS=1024: the cascades at half the game's size (a quarter of the texels to fill; 24 MiB
 * less video memory; for weak graphics cards). The heap stays as it is. */
static int smaller(void) {
    const char *env = getenv("BB_SUN_SHADOWS");
    return env && !strcmp(env, "1024");
}

static void find_setup(const uint8_t *code, uint64_t size) {
    if (site == -2) {
        site = -1;
        int found = 0;
        for (uint64_t i = 0; i + 0x58 < size; ++i)
            if (code[i] == 0x48 && code[i + 1] == 0xb8 && match_setup(code + i)) {
                site = (int64_t)i;
                ++found;
            }
        if (found != 1) {
            site = -1;
            printf("Sun shadows: the shadow setup was not found in this program (%d sites): left at 2048x2048\n", found);
        }
    }
}

/* The memory the render target heap needs on top of its size for "High": 0 when the option is off
 * or the setup code is not this renderer's. */
uint64_t runtime_sunshadow_extra(const uint8_t *code, uint64_t size) {
    if (!wanted()) return 0;
    find_setup(code, size);
    return site >= 0 ? SUN_SHADOW_EXTRA : 0;
}

/* The render resolution patch's word on the heap: it included the extra memory (1) or could not (0). */
void runtime_sunshadow_heap(int grown) { heap_state = grown ? 1 : -1; }

/* A memory table entry {id, parent, size, alignment} with a size in [low, high]. */
static uint8_t *find_entry(uint8_t *code, uint64_t from, uint64_t image_end, uint32_t id, uint32_t parent,
                           uint64_t alignment, uint64_t low, uint64_t high, int *count) {
    uint8_t *entry = NULL;
    *count = 0;
    for (uint64_t i = from & ~(uint64_t)7; i + 24 <= image_end; i += 8) {
        uint32_t entry_id, entry_parent;
        uint64_t entry_size, entry_alignment;
        memcpy(&entry_id, code + i, 4);
        memcpy(&entry_parent, code + i + 4, 4);
        memcpy(&entry_size, code + i + 8, 8);
        memcpy(&entry_alignment, code + i + 16, 8);
        if (entry_id != id || entry_parent != parent || entry_alignment != alignment || entry_size < low ||
            entry_size > high)
            continue;
        entry = code + i;
        ++*count;
    }
    return entry;
}

/* The heap at the game's own render size (the render resolution patch did not size it): entry 0x85
 * under the GPU context (561 MiB in U3, 497 MiB in U1/U2) and the context's total (entry 3, about
 * 3 GiB, kept below 4 GiB: the engine holds it in 32 bits) grow by the extra, and with them the
 * direct memory context's check (movabs rdx, 4608 MiB; xor ecx, ecx; mov rdi, rbx; call) and the
 * direct memory the runtime reports (BB_DMEM_MB, 5056 MiB) unless it is set. */
static int grow_heap(uint8_t *code, uint64_t size, uint64_t image_end) {
    static const uint8_t direct_check[16] = {0x48, 0xba, 0, 0, 0, 0x20, 1, 0, 0, 0, 0x31, 0xc9, 0x48, 0x89, 0xdf, 0xe8};
    const uint64_t cap = 4094ull << 20;
    int heaps = 0, totals = 0, checks = 0;
    uint8_t *heap = find_entry(code, size, image_end, 0x85, 6, 0x80, 280ull << 20, 1123ull << 20, &heaps);
    uint8_t *total = find_entry(code, size, image_end, 3, 2, 0x100000, 1526ull << 20, cap, &totals);
    uint8_t *check = NULL;
    for (uint64_t i = 0; i + 64 < size; ++i)
        if (code[i] == 0x48 && !memcmp(code + i, direct_check, 16)) {
            check = code + i;
            ++checks;
        }
    if (heaps != 1 || totals != 1 || checks != 1) {
        printf("Sun shadows: the game's memory table was not found (%d heaps, %d totals, %d checks): left at 2048x2048\n",
               heaps, totals, checks);
        return 0;
    }
    uint64_t heap_size, total_size, expected;
    memcpy(&heap_size, heap + 8, 8);
    memcpy(&total_size, total + 8, 8);
    memcpy(&expected, check + 2, 8);
    if (total_size + SUN_SHADOW_EXTRA > cap) {
        printf("Sun shadows: no room left in the game's GPU memory (%.0f MiB of 4094): left at 2048x2048\n",
               total_size / 1048576.0);
        return 0;
    }
    heap_size += SUN_SHADOW_EXTRA;
    total_size += SUN_SHADOW_EXTRA;
    expected += SUN_SHADOW_EXTRA;
    memcpy(heap + 8, &heap_size, 8);
    memcpy(total + 8, &total_size, 8);
    memcpy(check + 2, &expected, 8);
    if (!getenv("BB_DMEM_MB")) {
        char dmem[48];
        snprintf(dmem, sizeof(dmem), "BB_DMEM_MB=%llu", 5056ull + (SUN_SHADOW_EXTRA >> 20));
#ifdef _WIN32
        _putenv(dmem);
#else
        putenv(strdup(dmem));
#endif
    }
    printf("Sun shadows: render target heap %.1f MiB, GPU memory %.1f MiB, direct %.1f MiB\n", heap_size / 1048576.0,
           total_size / 1048576.0, expected / 1048576.0);
    return 1;
}

/* After the render resolution patch: the size itself, once the heap has the room. */
void runtime_patch_sun_shadows(uint8_t *code, uint64_t size, uint64_t image_end) {
    const char *env = getenv("BB_SUN_SHADOWS");
    if (env && *env && strcmp(env, "ps4") && !wanted() && !smaller())
        printf("Sun shadows: BB_SUN_SHADOWS=%s is not known (ps4, high, high+, 1024): left at 2048x2048\n", env);
    patch_cascades(code, size);
    patch_filter(code, size);
    if (smaller()) {
        find_setup(code, size);
        if (site < 0) return;
        const uint32_t half = 1024;
        memcpy(code + site + 2, &half, 4);
        memcpy(code + site + 6, &half, 4);
        printf("Sun shadows: 4 cascades of %ux%u instead of 2048x2048 (setup at %#llx)\n", half, half,
               (unsigned long long)site);
        return;
    }
    if (!runtime_sunshadow_extra(code, size)) return;
    if (heap_state == 0) heap_state = grow_heap(code, size, image_end) ? 1 : -1;
    if (heap_state < 0) {
        printf("Sun shadows: the render target heap could not take %llu MiB more: left at 2048x2048\n",
               (unsigned long long)(SUN_SHADOW_EXTRA >> 20));
        return;
    }
    const uint32_t side = SUN_SHADOW_SIZE;
    memcpy(code + site + 2, &side, 4);
    memcpy(code + site + 6, &side, 4);
    printf("Sun shadows: high, 4 cascades of %ux%u instead of 2048x2048 (setup at %#llx)\n", side, side,
           (unsigned long long)site);
}
