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
 * The code is recognised by its bytes, once; anything else is left as it is (logged). */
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
    return env && (!strcmp(env, "high") || !strcmp(env, "4096"));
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

/* The memory the render target heap needs on top of its size for "High": 0 when the option is off
 * or the setup code is not this renderer's. */
uint64_t runtime_sunshadow_extra(const uint8_t *code, uint64_t size) {
    if (!wanted()) return 0;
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
    if (env && *env && strcmp(env, "ps4") && !wanted())
        printf("Sun shadows: BB_SUN_SHADOWS=%s is not known (ps4, high): left at 2048x2048\n", env);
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
