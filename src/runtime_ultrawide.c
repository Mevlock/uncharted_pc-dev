/* Ultrawide (Hor+) and field of view for the three games, applied to the loaded game code in
 * memory (the files are not changed). Technique from the Uncharted Ultrawide Patcher 1.2.
 *
 * The engine's perspective projections (CreatePerspectiveProjectionZoom / ...InfiniteFar in
 * rendercamera.h), view frustum planes and corners (culling) and view-ray constants are built
 * from two adjacent camera fields read back to back: the inverse aspect ratio (height / width,
 * field F) and the zoom (1 / tan of half the horizontal field of view, F + 4). Every place that
 * reads both of them gets them scaled: inverse aspect by k = (16/9) / (width/height), zoom by
 * k / fov. The horizontal view widens to the screen's aspect while the vertical one stays as on
 * 16:9 (Hor+), culling widens with it, and fov > 1 widens both directions. Code reading only one
 * field (level of detail by on-screen size) keeps the original. Each read jumps to a stub in the
 * zero padding at the end of the code segment: the original instruction, a vmulss by the
 * constant, a jump back.
 *
 * BB_ULTRAWIDE: auto (default: the window, or the screen in fullscreen), 0 (off), or WIDTHxHEIGHT.
 * BB_FOV: percent of the game's field of view, 100 (default) to 150. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gpu/shim/bbport_sizes.h"
#ifdef _WIN32
#include <windows.h>
#endif

/* Read by the presenter: stretch the frame over the whole window instead of letterboxing it. */
int runtime_ultrawide_fill;
/* The horizontal factor k (<= 1): the UI drawn over a widened frame is squeezed by it back to
 * its 16:9 layout (the pipeline cache's ultrawide UI vertex shaders). */
float runtime_ultrawide_scale = 1.0f;
/* The output's shape the view was widened for (0: not widened): the presenter makes and shows frames that fill the
 * window at it (an output of another shape: letterboxed, not stretched). */
float runtime_ultrawide_aspect;
/* Set when BB_RENDER_RES patched the display mode: the presenter shows frames that do not fill
 * the window at 16:9 (the game's layout stretched over the larger buffer). */
int runtime_render_resolution;
unsigned runtime_render_width, runtime_render_height;

/* The widened constants, and the block the stubs read them from when it can be switched. */
static float wide_constants[4];
/* The constants for the other frames: all 1 (the game's own view), unless BB_RENDER_RES renders
 * into a buffer wider than 16:9 (the game then builds its camera from the buffer's shape). */
static float narrow_constants[4] = {1.0f, 1.0f, 1.0f, 1.0f};
static float *volatile switch_constants;

/* Gameplay frames get the widened view, others (menus, title screens, loading) the game's own:
 * called by the presenter for each frame it prepares. The game builds its camera a frame or
 * two ahead, so a switch shows up that much later. */
static int selected = -1; /* the constants the block holds: 1 widened, 0 the game's own, -1 to be written */
void runtime_ultrawide_select(int wide) {
    float *constants = switch_constants;
    if (!constants || wide == selected) return;
    selected = wide;
    for (int i = 0; i < 4; ++i) {
        float value = wide ? wide_constants[i] : narrow_constants[i];
        __atomic_store(&constants[i], &value, __ATOMIC_RELAXED);
    }
}

/* The field of view while the game runs (the in-game menu, gpu/shim/bbport_live.h). The zoom's factors are two of
 * the widened constants: kz / fov and fov / kz (kz: the Hor+ factor of the zoom, fixed by the window's shape). */
static float zoom_factor = 1.0f;
static unsigned fov_percent = 100;
static void set_fov_constants(unsigned percent) {
    const float fov = (float)percent / 100.0f;
    fov_percent = percent;
    wide_constants[2] = zoom_factor / fov;
    wide_constants[3] = fov / zoom_factor;
}
/* The camera's reads go through the stubs and their constants are in the block the presenter rewrites: a new field
 * of view can be taken over. */
int runtime_fov_live(void) { return switch_constants != NULL; }
/* At the renderer's frame boundary, before runtime_ultrawide_select (the same thread): the field of view the
 * following frames are built with, 60 to 150 percent. The block is written again by the select that follows, each
 * constant as one aligned store (the game builds its cameras a frame or two ahead, on its own threads: a camera
 * built during the change may take the zoom and its inverse from either side of it, for that one build). */
void runtime_fov_take(unsigned percent) {
    if (percent == fov_percent || percent < 60 || percent > 150 || !switch_constants) return;
    set_fov_constants(percent);
    selected = -1;
}

/* A writable page within 2 GiB of the code (rel32 from the stubs): from the pool reserved near the
 * image before the GPU started (`code` is the image). */
void *runtime_near_image_alloc(size_t size); /* runtime_memory.c */
/* The scene at its own size (runtime_scenesize.c, BB_SCENE_OWN_SIZE=1). */
int runtime_scenesize_pair2(unsigned *width, unsigned *height);
extern int runtime_scene_own_size; /* runtime_scenesize.c: the scene at its own size was set up */
void runtime_scenesize_patch(uint8_t *code, uint64_t size);
/* Sun shadows "High" (runtime_sunshadow.c): the memory its larger depth array needs from the render
 * target heap 0x85 (0: off), and whether the heap sizing below included it. */
uint64_t runtime_sunshadow_extra(const uint8_t *code, uint64_t size);
void runtime_sunshadow_heap(int grown);
static float *alloc_near(uint8_t *code, uint64_t size) {
    (void)code;
    (void)size;
    return (float *)runtime_near_image_alloc(4096);
}

typedef struct {
    uint8_t op;  /* 0x10 vmovss, 0x59 vmulss, 0x5e vdivss */
    uint8_t reg; /* destination xmm */
    uint8_t base;
    uint8_t len;
    int32_t disp;
} ScalarOp;

/* A VEX scalar-single op (pp = F3, map 0F) with a [base + disp32] operand, no index. */
static int decode_scalar(const uint8_t *code, uint64_t size, uint64_t at, ScalarOp *op) {
    if (at + 10 > size) return 0;
    const uint8_t *c = code + at;
    int r, b = 0, vvvv, q;
    if (c[0] == 0xc5) {
        if ((c[1] & 3) != 2) return 0;
        r = !(c[1] & 0x80);
        vvvv = (~c[1] >> 3) & 15;
        q = 2;
    } else if (c[0] == 0xc4) {
        if ((c[1] & 31) != 1 || (c[2] & 3) != 2 || !(c[1] & 0x40)) return 0; /* map 0F, no VEX.X */
        r = !(c[1] & 0x80);
        b = !(c[1] & 0x20);
        vvvv = (~c[2] >> 3) & 15;
        q = 3;
    } else
        return 0;
    const uint8_t opcode = c[q], modrm = c[q + 1];
    if (opcode != 0x10 && opcode != 0x59 && opcode != 0x5e) return 0;
    if ((modrm >> 6) != 2) return 0;
    q += 2;
    int base = modrm & 7;
    if (base == 4) {
        const uint8_t sib = c[q++];
        if (((sib >> 3) & 7) != 4) return 0;
        base = sib & 7;
    }
    if (opcode == 0x10 && vvvv) return 0;
    op->op = opcode;
    op->reg = (uint8_t)(((modrm >> 3) & 7) | (r << 3));
    op->base = (uint8_t)(base | (b << 3));
    memcpy(&op->disp, c + q, 4);
    op->len = (uint8_t)(q + 4);
    return 1;
}

static int64_t find_bytes(const uint8_t *hay, uint64_t size, const void *needle, uint64_t n) {
    for (uint64_t i = 0; i + n <= size; ++i)
        if (hay[i] == *(const uint8_t *)needle && !memcmp(hay + i, needle, n)) return (int64_t)i;
    return -1;
}

/* Places that load the address of a zero-terminated string: lea r64, [rip + rel32]. */
static int string_refs(const uint8_t *code, uint64_t size, const char *name, uint64_t *out, int max) {
    const int64_t at = find_bytes(code, size, name, strlen(name) + 1);
    if (at < 0) return 0;
    int count = 0;
    for (uint64_t p = 0; p + 7 <= size && count < max; ++p) {
        if ((code[p] != 0x48 && code[p] != 0x4c) || code[p + 1] != 0x8d || (code[p + 2] & 0xc7) != 0x05)
            continue;
        int32_t rel;
        memcpy(&rel, code + p + 3, 4);
        if ((int64_t)p + 7 + rel == at) out[count++] = p;
    }
    return count;
}

enum { MAX_ANCHORS = 32, MAX_READS = 512, MAX_SITES = 64 };
typedef struct { uint64_t at; ScalarOp op; } Read;

static uint64_t distance(uint64_t a, uint64_t b) { return a > b ? a - b : b - a; }

/* The camera's inverse-aspect field: loaded right before the zoom, from the same register, in
 * the projection builders. The most frequent such offset near their assertions. */
static int camera_field(const uint8_t *code, uint64_t size, const uint64_t *anchors, int count, uint32_t *field) {
    uint32_t seen[MAX_SITES];
    int n = 0;
    for (int a = 0; a < count; ++a)
        for (uint64_t q = anchors[a] > 0x200 ? anchors[a] - 0x200 : 0; q <= anchors[a]; ++q) {
            ScalarOp first, second;
            if (!decode_scalar(code, size, q, &first) || first.op != 0x10) continue;
            if (!decode_scalar(code, size, q + first.len, &second) || second.op != 0x10) continue;
            if (second.base != first.base || second.disp != first.disp + 4) continue;
            if (first.disp < 0x100 || first.disp >= 0x1000 || (first.disp & 3)) continue;
            if (n < MAX_SITES) seen[n++] = (uint32_t)first.disp;
        }
    int best = 0, tie = 0;
    for (int i = 0; i < n; ++i) {
        int votes = 0;
        for (int j = 0; j < n; ++j) votes += seen[j] == seen[i];
        if (votes > best) { best = votes; *field = seen[i]; tie = 0; }
        else if (votes == best && seen[i] != *field) tie = 1;
    }
    return best >= 2 && !tie;
}

static int parse_size(const char *s, unsigned *w, unsigned *h) {
    char *end;
    unsigned long a = strtoul(s, &end, 10);
    if (end == s || (*end != 'x' && *end != 'X')) return 0;
    unsigned long b = strtoul(end + 1, &end, 10);
    if (!a || !b || a > 32768 || b > 32768) return 0;
    *w = (unsigned)a;
    *h = (unsigned)b;
    return 1;
}

/* The output size the frame is shown at: BB_ULTRAWIDE=WxH, else in fullscreen the screen (the fullscreen output size
 * BB_FULLSCREEN_RES when one below the desktop's is chosen: gpu/shim/bbport_sizes.h), else the window
 * (BB_WINDOW_SIZE, as the launcher sets them). */
static int output_size(unsigned *w, unsigned *h) {
    const char *mode = getenv("BB_ULTRAWIDE");
    if (mode && parse_size(mode, w, h)) return 1;
    const char *fullscreen = getenv("BB_FULLSCREEN");
    if (fullscreen && fullscreen[0] == '1') {
#ifdef _WIN32
        DEVMODEW dm;
        memset(&dm, 0, sizeof(dm));
        dm.dmSize = sizeof(dm);
        if (EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &dm) && dm.dmPelsWidth && dm.dmPelsHeight) {
            bb_fullscreen_size(dm.dmPelsWidth, dm.dmPelsHeight, w, h);
            return 1;
        }
#endif
    }
    const char *window = getenv("BB_WINDOW_SIZE");
    return window && parse_size(window, w, h);
}

static int render_resolution(const uint8_t *code, uint64_t size, uint64_t image_end, unsigned *width,
                             unsigned *height);

/* U1's ordinary camera constructor (US 1.02: 0x2cb3e0) creates a right-handed
 * basis; its reflection constructor (0x2cb590) reflects all three vectors and
 * therefore reverses that handedness. Preserve square, positive-handed cameras
 * (including the non-90-degree flashlight), but still widen mirrored views.
 * Finite negative determinants identify reflected views. Zero/non-finite bases
 * retain the old zoom~=1 cube-face guard rather than changing unknown cameras.
 * The three basis vectors precede inverse aspect F by 0x40, 0x30 and 0x20.
 *
 * Preserve the complete guest red zone, flags, XMM/YMM registers and MXCSR.
 * Legacy SSE touches only the saved low 128 bits of XMM0-2. Scratch is below
 * the red zone; a temporary masked MXCSR prevents malformed camera data from
 * raising a new floating-point exception while classifying the basis. */
static uint8_t *emit_u1_camera_guard(uint8_t *c, uint8_t *back, uint8_t base,
                                     uint32_t field, uint32_t lo_bits, uint32_t hi_bits) {
#define EMIT(...) do { const uint8_t bytes[] = {__VA_ARGS__}; memcpy(c, bytes, sizeof(bytes)); c += sizeof(bytes); } while (0)
    uint8_t *aspect_jump[2], *unknown_jump[3], *zoom_jump[2], *negative_jump;
    EMIT(0x48, 0x8d, 0xa4, 0x24, 0x80, 0xff, 0xff, 0xff, 0x9c); /* lea rsp,[rsp-128]; pushfq */
    for (int b = 0; b < 2; ++b) {
        if (base >= 8) *c++ = 0x41;
        EMIT(0x81, (uint8_t)(0xb8 | (base & 7)));
        if ((base & 7) == 4) *c++ = 0x24;
        memcpy(c, &field, 4);
        memcpy(c + 4, b ? &hi_bits : &lo_bits, 4);
        c += 8;
        EMIT(0x0f, b ? 0x87 : 0x82); /* ja/jb apply, rel32 */
        aspect_jump[b] = c; c += 4;
    }
    EMIT(0x48, 0x8d, 0x64, 0x24, 0xc0,       /* lea rsp,[rsp-64] */
         0x0f, 0x11, 0x04, 0x24,             /* movups [rsp],xmm0 */
         0x0f, 0x11, 0x4c, 0x24, 0x10,       /* movups [rsp+16],xmm1 */
         0x0f, 0x11, 0x54, 0x24, 0x20,       /* movups [rsp+32],xmm2 */
         0x0f, 0xae, 0x5c, 0x24, 0x30,       /* stmxcsr [rsp+48] */
         0xc7, 0x44, 0x24, 0x34, 0x80, 0x1f, 0, 0, /* masked, round-to-nearest MXCSR */
         0x0f, 0xae, 0x54, 0x24, 0x34);      /* ldmxcsr [rsp+52] */
    /* movups xmm(reg),[base+disp32], including r12's SIB byte. */
#define LOAD_BASIS(reg, offset) do { \
        const uint32_t disp = field - (offset); \
        if (base >= 8) *c++ = 0x41; \
        EMIT(0x0f, 0x10, (uint8_t)(0x80 | ((reg) << 3) | (base & 7))); \
        if ((base & 7) == 4) *c++ = 0x24; \
        memcpy(c, &disp, 4); c += 4; \
    } while (0)
    LOAD_BASIS(0, 0x40);
    LOAD_BASIS(1, 0x30);
    EMIT(0x0f, 0x28, 0xd0,                   /* movaps xmm2,xmm0 */
         0x0f, 0xc6, 0xc0, 0xc9,             /* shufps xmm0,xmm0,yzx */
         0x0f, 0xc6, 0xc9, 0xd2,             /* shufps xmm1,xmm1,zxy */
         0x0f, 0x59, 0xc1);                  /* mulps xmm0,xmm1 */
    LOAD_BASIS(1, 0x30);
    EMIT(0x0f, 0xc6, 0xd2, 0xd2,             /* shufps xmm2,xmm2,zxy */
         0x0f, 0xc6, 0xc9, 0xc9,             /* shufps xmm1,xmm1,yzx */
         0x0f, 0x59, 0xd1,                   /* mulps xmm2,xmm1 */
         0x0f, 0x5c, 0xc2);                  /* subps xmm0,xmm2: cross(right,up) */
    LOAD_BASIS(1, 0x20);
    EMIT(0x0f, 0x59, 0xc1,                   /* mulps xmm0,xmm1 */
         0x0f, 0x28, 0xc8,                   /* movaps xmm1,xmm0 */
         0x0f, 0x12, 0xd0,                   /* movhlps xmm2,xmm0: z to low lane */
         0x0f, 0xc6, 0xc9, 0x55,             /* y to low lane */
         0xf3, 0x0f, 0x58, 0xc1,             /* addss xmm0,xmm1 */
         0xf3, 0x0f, 0x58, 0xc2);            /* addss xmm0,xmm2: determinant */
    EMIT(0x66, 0x0f, 0x76, 0xd2,             /* pcmpeqd xmm2,xmm2 */
         0x66, 0x0f, 0x72, 0xd2, 0x01,       /* psrld xmm2,1: clear sign bit */
         0x0f, 0x28, 0xc8, 0x0f, 0x54, 0xca, /* xmm1 = abs(determinant) */
         0x66, 0x0f, 0x72, 0xd2, 0x17,
         0x66, 0x0f, 0x72, 0xf2, 0x17,       /* xmm2 = positive infinity */
         0x0f, 0x2e, 0xca, 0x0f, 0x8a);      /* ucomiss abs(det),+inf; jp unknown */
    unknown_jump[0] = c; c += 4;
    EMIT(0x0f, 0x83);                         /* jae unknown: +/-infinity */
    unknown_jump[1] = c; c += 4;
    EMIT(0x0f, 0x57, 0xd2, 0x0f, 0x2e, 0xc2, 0x0f, 0x82); /* det<0: reflected view */
    negative_jump = c; c += 4;
    EMIT(0x0f, 0x84);                         /* det==0: unknown basis */
    unknown_jump[2] = c; c += 4;
#define RESTORE_SCRATCH() EMIT( \
         0x0f, 0x10, 0x04, 0x24, \
         0x0f, 0x10, 0x4c, 0x24, 0x10, \
         0x0f, 0x10, 0x54, 0x24, 0x20, \
         0x0f, 0xae, 0x54, 0x24, 0x30, \
         0x48, 0x8d, 0x64, 0x24, 0x40)
#define RESTORE_FLAGS() EMIT(0x9d, 0x48, 0x8d, 0xa4, 0x24, 0x80, 0, 0, 0)
    RESTORE_SCRATCH();
    RESTORE_FLAGS();
    *c++ = 0xe9; /* positive square camera: return without scaling */
    int32_t rel = (int32_t)(back - (c + 4));
    memcpy(c, &rel, 4); c += 4;
    for (int b = 0; b < 3; ++b) {
        rel = (int32_t)(c - (unknown_jump[b] + 4));
        memcpy(unknown_jump[b], &rel, 4);
    }
    RESTORE_SCRATCH();
    /* Unknown handedness: preserve precisely the upstream 90-degree cube test. */
    for (int b = 0; b < 2; ++b) {
        const uint32_t zoom = field + 4;
        if (base >= 8) *c++ = 0x41;
        EMIT(0x81, (uint8_t)(0xb8 | (base & 7)));
        if ((base & 7) == 4) *c++ = 0x24;
        memcpy(c, &zoom, 4);
        memcpy(c + 4, b ? &hi_bits : &lo_bits, 4);
        c += 8;
        EMIT(0x0f, b ? 0x87 : 0x82);
        zoom_jump[b] = c; c += 4;
    }
    RESTORE_FLAGS();
    *c++ = 0xe9;
    rel = (int32_t)(back - (c + 4));
    memcpy(c, &rel, 4); c += 4;
    rel = (int32_t)(c - (negative_jump + 4));
    memcpy(negative_jump, &rel, 4);
    RESTORE_SCRATCH();
    for (int b = 0; b < 2; ++b) {
        rel = (int32_t)(c - (aspect_jump[b] + 4));
        memcpy(aspect_jump[b], &rel, 4);
        rel = (int32_t)(c - (zoom_jump[b] + 4));
        memcpy(zoom_jump[b], &rel, 4);
    }
    RESTORE_FLAGS();
#undef RESTORE_FLAGS
#undef RESTORE_SCRATCH
#undef LOAD_BASIS
#undef EMIT
    return c; /* mirrored, non-cube unknown, or non-square camera: apply the usual multiplier */
}

/* U2 and U3 build their cameras like U1 (rendercamera.cpp, F = 0x250 in all their releases):
 * the ordinary constructor, its inlined copies (the spot lights' shadow cameras: inverse aspect 1,
 * zoom 1 / tan of half the cone) and the cube faces make right-handed bases, the reflection
 * constructor mirrors all three vectors. So the same classification keeps their flashlights and
 * other spot lights at the game's projection and still widens the reflections. Their 1.02 builds
 * have only 6-9 KB of code padding (U2: 36 reads), too little for the U1 guard in every stub, so
 * the classification is emitted once (emit_shared_camera_guard: the U1 guard on rax, which holds
 * the camera, returning eax = 0 keep, 1 widen) and each stub calls it (emit_camera_guard_call). */
static uint8_t *emit_shared_camera_guard(uint8_t *c, uint32_t field, uint32_t lo_bits, uint32_t hi_bits) {
    /* The guard jumps to its keep label (after the widen return) on a kept camera: its address
     * comes from the guard's length, which does not depend on the target. */
    uint8_t trial[0x200];
    const uint64_t length = (uint64_t)(emit_u1_camera_guard(trial, trial, 0, field, lo_bits, hi_bits) - trial);
    uint8_t *keep = c + length + 6;
    c = emit_u1_camera_guard(c, keep, 0, field, lo_bits, hi_bits);
    const uint8_t tail[] = {0xb8, 1, 0, 0, 0, 0xc3, /* widen: mov eax,1; ret */
                            0x31, 0xc0, 0xc3};     /* keep: xor eax,eax; ret */
    memcpy(c, tail, sizeof(tail));
    return c + sizeof(tail);
}

/* One stub's call of the shared check, after the original read: guest flags, rax and the 128-byte
 * red zone are kept; a kept camera jumps back, a widened one falls through to the multiplier. */
static uint8_t *emit_camera_guard_call(uint8_t *c, uint8_t *back, uint8_t base, const uint8_t *check) {
    const uint8_t enter[] = {0x48, 0x8d, 0x64, 0x24, 0x80, /* lea rsp,[rsp-128] */
                             0x9c, 0x50};                  /* pushfq; push rax */
    memcpy(c, enter, sizeof(enter));
    c += sizeof(enter);
    if (base) { /* mov rax, base */
        *c++ = base >= 8 ? 0x4c : 0x48;
        *c++ = 0x89;
        *c++ = (uint8_t)(0xc0 | ((base & 7) << 3));
    }
    *c++ = 0xe8; /* call check */
    int32_t rel = (int32_t)(check - (c + 4));
    memcpy(c, &rel, 4);
    c += 4;
    const uint8_t decide[] = {0x85, 0xc0, 0x58, /* test eax,eax; pop rax */
                              0x75, 14};        /* jnz widen (over the 14-byte keep path) */
    memcpy(c, decide, sizeof(decide));
    c += sizeof(decide);
    const uint8_t leave[] = {0x9d, 0x48, 0x8d, 0xa4, 0x24, 0x80, 0, 0, 0}; /* popfq; lea rsp,[rsp+128] */
    memcpy(c, leave, sizeof(leave));
    c += sizeof(leave);
    *c++ = 0xe9; /* keep: jmp back */
    rel = (int32_t)(back - (c + 4));
    memcpy(c, &rel, 4);
    c += 4;
    memcpy(c, leave, sizeof(leave)); /* widen */
    return c + sizeof(leave);
}

void runtime_patch_ultrawide(uint8_t *code, uint64_t size, uint64_t image_end) {
    const char *mode = getenv("BB_ULTRAWIDE");
    const int off = mode && mode[0] == '0' && mode[1] == 0;
    /* BB_RENDER_RES (runtime_patch_resolution): the game takes its camera's aspect from the render
     * buffer, which keeps the horizontal view and crops the vertical one when the buffer is wider
     * than 16:9. The inverse aspect is scaled back by c = buffer aspect / (16/9) on every frame,
     * so the view is the 16:9 one stretched over the buffer like the UI (the presenter shows
     * those frames at 16:9) before any widening. */
    float c = 1.0f;
    unsigned render_w, render_h;
    if (render_resolution(code, size, image_end, &render_w, &render_h)) {
        c = (float)render_w / (float)render_h / (16.0f / 9.0f);
        /* (narrower buffers, 16:10: c < 1 brings the game's camera, which keeps the horizontal view and shows more height, back to
         * the 16:9 one too; the taller view comes from k below) */
    }
    unsigned width = 1920, height = 1080;
    /* Off, or no output size known: the 16:9 view. The camera's reads are routed through the stubs all the same,
     * with constants of 1 where nothing is widened (x * 1.0f is x), so the field of view can change while the game
     * runs (runtime_fov_take). */
    if (off || !output_size(&width, &height)) {
        width = 1920;
        height = 1080;
    }
    const char *fov_env = getenv("BB_FOV");
    unsigned fov_pct = fov_env ? (unsigned)strtoul(fov_env, NULL, 10) : 100;
    if (fov_pct < 60 || fov_pct > 150) fov_pct = 100;
    const float aspect = (float)width / (float)height;
    const int wide = aspect > 16.0f / 9.0f + 0.01f;
    /* Narrower than 16:9 (16:10, 4:3): Vert+, the horizontal view stays the 16:9 one and the vertical one grows: the inverse aspect is
     * scaled by (16/9) / aspect (> 1) and the zoom not; gameplay frames fill the window, their UI is squeezed back to 16:9 vertically. */
    const int narrow = aspect < 16.0f / 9.0f - 0.01f;
    const float k = wide || narrow ? (16.0f / 9.0f) / aspect : 1.0f;
    const float kz = wide ? k : 1.0f;   /* the zoom's factor: Hor+ widens the horizontal view, Vert+ keeps it */

    uint64_t persp[MAX_ANCHORS], ortho[MAX_ANCHORS];
    int np = string_refs(code, size, "CreatePerspectiveProjectionZoom", persp, MAX_ANCHORS / 2);
    np += string_refs(code, size, "CreatePerspectiveProjectionZoomInfiniteFar", persp + np, MAX_ANCHORS / 2);
    const int no = string_refs(code, size, "CreateOrthographicProjection", ortho, MAX_ANCHORS);
    uint32_t field;
    if (!np || !camera_field(code, size, persp, np, &field)) {
        printf("Ultrawide: camera projection not found, the view stays 16:9\n");
        return;
    }

    /* Every [reg + disp32] scalar read of F - 8, F and F + 4. */
    static Read reads[MAX_READS];
    int nr = 0;
    for (uint64_t e = 4; e + 4 <= size; ++e) {
        uint32_t v;
        memcpy(&v, code + e, 4);
        if (v != field - 8 && v != field && v != field + 4) continue;
        for (unsigned len = 7; len <= 10; ++len) {
            ScalarOp op;
            if (e + 4 < len) continue;
            if (decode_scalar(code, size, e + 4 - len, &op) && op.len == len && (uint32_t)op.disp == v) {
                if (nr == MAX_READS) { printf("Ultrawide: too many camera reads, not applied\n"); return; }
                reads[nr].at = e + 4 - len;
                reads[nr].op = op;
                ++nr;
            }
        }
    }
    /* Camera reads only: not the stack frame, not a getter (read then jmp/ret), not next to a
     * read of F - 8 from the same register (another structure), not in the orthographic builder. */
    static Read kept[MAX_READS];
    int nk = 0;
    for (int i = 0; i < nr; ++i) {
        const Read *r = &reads[i];
        if ((uint32_t)r->op.disp == field - 8 || r->op.base == 4 || r->op.base == 5) continue;
        const uint8_t next = code[r->at + r->op.len];
        if (next == 0xeb || next == 0xe9 || next == 0xc3) continue;
        int other = 0;
        for (int j = 0; j < nr && !other; ++j)
            other = (uint32_t)reads[j].op.disp == field - 8 && reads[j].op.op == 0x10 &&
                    reads[j].op.base == r->op.base && distance(reads[j].at, r->at) < 0x40;
        if (other) continue;
        uint64_t nearest = UINT64_MAX;
        int in_ortho = 0;
        for (int a = 0; a < np; ++a)
            if (persp[a] >= r->at && persp[a] - r->at < 0x200 && persp[a] - r->at < nearest) { nearest = persp[a] - r->at; in_ortho = 0; }
        for (int a = 0; a < no; ++a)
            if (ortho[a] >= r->at && ortho[a] - r->at < 0x200 && ortho[a] - r->at < nearest) { nearest = ortho[a] - r->at; in_ortho = 1; }
        if (!in_ortho) kept[nk++] = *r;
    }
    /* Sites: reads with a read of the other field from the same register close by. */
    static Read sites[MAX_SITES];
    int ns = 0;
    for (int i = 0; i < nk; ++i) {
        const uint32_t other = (uint32_t)kept[i].op.disp == field ? field + 4 : field;
        int paired = 0;
        for (int j = 0; j < nk && !paired; ++j)
            paired = j != i && (uint32_t)kept[j].op.disp == other && kept[j].op.base == kept[i].op.base &&
                     distance(kept[j].at, kept[i].at) < 0x130;
        if (!paired) continue;
        if (ns == MAX_SITES || (ns && sites[ns - 1].at + sites[ns - 1].op.len > kept[i].at)) {
            printf("Ultrawide: unexpected camera code, not applied\n");
            return;
        }
        sites[ns++] = kept[i];
    }
    if (ns < 4) {
        printf("Ultrawide: only %d camera reads found, not applied\n", ns);
        return;
    }
    /* Room for the stubs: the zero padding at the end of the code segment, whose last 0x80 bytes
     * stay free for the render resolution's movie stubs. (US U2 has 6360 bytes of padding: the
     * 8 KiB once asked for here left it without ultrawide.) */
    uint64_t pad = size;
    while (pad > 0 && code[pad - 1] == 0) --pad;
    const uint64_t cave = (pad + 0x100 + 0xff) & ~(uint64_t)0xff;
    const int screen_only = !getenv("BB_ULTRAWIDE_ALL_CAMERAS");
    /* run.py sets the current executable again after each collection game switch. U1's
     * flashlight uses a square camera whose zoom is not 1: widening it clips the beam's
     * falloff into a hard circle. Preserve square positive-handed U1 cameras, while its
     * reflected cameras still widen. U2/U3 make the same check in one shared routine after
     * their stubs (their 1.02 padding is too small for it in every stub). */
    const char *exe = getenv("BB_EXE");
    const int u1_guard = exe && strcmp(exe, "eboot.bin") == 0;
    const int shared_guard = screen_only && !u1_guard;
    const uint64_t stride = screen_only ? (u1_guard ? 0x1c0 : 0x50) : 0x40;
    uint64_t shared_size = 0;
    if (shared_guard) {
        uint8_t trial[0x200];
        shared_size = (uint64_t)(emit_shared_camera_guard(trial, field, 0, 0) - trial);
    }
    const uint64_t shared_at = cave + 0x20 + (uint64_t)ns * stride;
    if (shared_at + shared_size + 0x80 > size) {
        printf("Ultrawide: no room at the end of the game code, not applied\n");
        return;
    }
    if (screen_only && u1_guard) {
        /* The guard's length does not depend on the camera or the bounds; its longest form (an r12 base: SIB bytes)
         * plus the original read (up to 10 bytes), the vmulss and the jump back (13) must fit in one stub. */
        uint8_t trial[0x200];
        const uint64_t used = (uint64_t)(emit_u1_camera_guard(trial, trial, 12, field, 0, 0) - trial);
        if (used + 10 + 13 > stride) {
            printf("Ultrawide: the U1 camera check (%llu bytes) does not fit its stub, not applied\n",
                   (unsigned long long)used);
            return;
        }
    }
    if (shared_guard) {
        /* Likewise the call of the shared check (r12 base: REX byte) with the original read, vmulss and jump. */
        uint8_t trial[0x80];
        const uint64_t used = (uint64_t)(emit_camera_guard_call(trial, trial, 12, trial) - trial);
        if (used + 10 + 13 > stride) {
            printf("Ultrawide: the camera check call (%llu bytes) does not fit its stub, not applied\n",
                   (unsigned long long)used);
            return;
        }
    }
    /* Constants: k, 1/k (after a division), k/fov, fov/k. They live in a writable block near the
     * code so the presenter can switch them per frame (runtime_ultrawide_select): menus, title
     * screens and loading get the game's own view (all 1), gameplay the widened one. Without such
     * a block they stay in the padding, always widened. */
    wide_constants[0] = k * c;
    wide_constants[1] = 1.0f / (k * c);
    narrow_constants[0] = c;
    narrow_constants[1] = 1.0f / c;
    zoom_factor = kz;
    set_fov_constants(fov_pct);
    float *constants = alloc_near(code, size);
    if (constants) {
        for (int i = 0; i < 4; ++i) constants[i] = narrow_constants[i];
    } else {
        constants = (float *)(code + cave);
        memcpy(constants, wide_constants, sizeof(wide_constants));
    }
    static const uint8_t nops[6][5] = {{0}, {0x90}, {0x66, 0x90}, {0x0f, 0x1f, 0x00}, {0x0f, 0x1f, 0x40, 0x00},
                                       {0x0f, 0x1f, 0x44, 0x00, 0x00}};
    /* Diagnosis: BB_ULTRAWIDE_SKIP=first-last leaves those camera reads (indices in address
     * order, 0-based) unpatched, to find one that must keep the game's values. */
    int skip_first = -1, skip_last = -1;
    const char *skip = getenv("BB_ULTRAWIDE_SKIP");
    if (skip) {
        char *end;
        skip_first = (int)strtol(skip, &end, 10);
        skip_last = *end == '-' ? (int)strtol(end + 1, NULL, 10) : skip_first;
        for (int s = 0; s < ns; ++s)
            printf("Ultrawide: camera read %d at %#llx%s\n", s, (unsigned long long)sites[s].at,
                   s >= skip_first && s <= skip_last ? " (skipped)" : "");
    }
    /* Square cameras keep the game's projection: every camera goes through the same projection
     * code (render-camera.h), and the point light shadow cubes (inverse aspect 1), scaled like
     * the screen, were drawn with another projection than the lighting reads them with (U3's
     * hand torch lit one cube face, a trapezoid, above 1080p, where the inverse aspect and the
     * zoom are scaled differently). A camera whose inverse aspect (the field, F) and zoom (F + 4)
     * are both 1 within 0.5% (a 90 degree cube face) is left alone; every other camera is widened,
     * the screen's views and the reflections too: square reflection cameras (U3's pub mirror,
     * water) kept a 16:9 view while the widened screen sampled them, so the screen's ultrawide
     * sides showed the reflection's clamped edge (bands, 2026-10-24). The handedness check
     * (emit_u1_camera_guard; in each stub for U1, shared for U2/U3) additionally keeps the
     * non-90-degree spot lights (flashlights: square, right-handed) without excluding the
     * reflected views (mirrored). The check keeps the flags
     * (pushfq/popfq): some reads sit between a compare and its jump. */
    const float square_lo = 0.995f, square_hi = 1.005f;
    uint32_t lo_bits, hi_bits;
    memcpy(&lo_bits, &square_lo, 4);
    memcpy(&hi_bits, &square_hi, 4);
    if (shared_guard) emit_shared_camera_guard(code + shared_at, field, lo_bits, hi_bits);
    for (int s = 0; s < ns; ++s) {
        if (s >= skip_first && s <= skip_last) continue;
        const uint64_t at = sites[s].at, stub = cave + 0x20 + (uint64_t)s * stride;
        const uint8_t len = sites[s].op.len, reg = sites[s].op.reg, base = sites[s].op.base;
        uint8_t *c = code + stub;
        memcpy(c, code + at, len);
        c += len;
        if (screen_only && u1_guard)
            c = emit_u1_camera_guard(c, code + at + len, base, field, lo_bits, hi_bits);
        else if (shared_guard)
            c = emit_camera_guard_call(c, code + at + len, base, code + shared_at);
        const float *constant =
            constants + ((uint32_t)sites[s].op.disp == field ? 0 : 2) + (sites[s].op.op == 0x5e ? 1 : 0);
        /* vmulss xmm(reg), xmm(reg), [rip + constant] */
        c[0] = 0xc5;
        c[1] = (uint8_t)((reg < 8 ? 0x80 : 0) | ((~reg & 15) << 3) | 2);
        c[2] = 0x59;
        c[3] = (uint8_t)(((reg & 7) << 3) | 5);
        int32_t rel = (int32_t)((intptr_t)constant - (intptr_t)(c + 8));
        memcpy(c + 4, &rel, 4);
        c += 8;
        c[0] = 0xe9; /* jmp back */
        rel = (int32_t)((int64_t)(at + len) - (int64_t)(c - code + 5));
        memcpy(c + 1, &rel, 4);
        uint8_t *site = code + at;
        site[0] = 0xe9; /* jmp stub */
        rel = (int32_t)((int64_t)stub - (int64_t)(at + 5));
        memcpy(site + 1, &rel, 4);
        memcpy(site + 5, nops[len - 5], len - 5u);
    }
    runtime_ultrawide_fill = wide || narrow;
    runtime_ultrawide_aspect = runtime_ultrawide_fill ? aspect : 0.0f;
    /* the UI squeeze: k on x (Hor+), or minus the vertical factor aspect / (16/9) (Vert+: y; emit_spirv_special.cpp) */
    runtime_ultrawide_scale = narrow ? -(aspect / (16.0f / 9.0f)) : k;
    if (constants != (float *)(code + cave)) switch_constants = constants;
    printf("Ultrawide: %d camera reads widened for %ux%u (field %#x), field of view %u%%%s, render aspect "
           "correction %.3f\n",
           ns, width, height, field, fov_pct, switch_constants ? ", gameplay only" : "", c);
}

/* Render resolution (BB_RENDER_RES=WIDTHxHEIGHT; U1, U2 and U3 share every piece below): the
 * engine's display mode table
 * (one setter per mode: 1280x720, 1920x1080, 1024x600, 1168x657) fills a global display config:
 * the render size three times (+0x08, +0x18, +0x24, with the 16:9 aspect at +0x20/+0x2c), the
 * output size (+0x38), an eighth/quarter size (+0x40/+0x44), and passes the size as floats to the
 * view setup. The 1920x1080 mode and the config's constructors get the new size; the aspect
 * stays 16:9, so the image is widened by the ultrawide camera patch like the 1080p one was and
 * the menus and the UI keep their layout. */
static int match_mode_block(const uint8_t *p, uint8_t m) {
    static const uint8_t fields[12] = {0x08, 0x0c, 0x14, 0x18, 0x1c, 0x20, 0x24, 0x28, 0x2c, 0x10, 0x40, 0x44};
    static const uint32_t values[12] = {1920, 1080, 0, 1920, 1080, 0x3fe38e39, 1920, 1080, 0x3fe38e39,
                                        0x3f800000, 0xf0, 0x10e};
    for (int i = 0; i < 12; ++i) {
        const uint8_t *q = p + 7 * i;
        if (q[0] != 0xc7 || q[1] != m || q[2] != fields[i] || memcmp(q + 3, &values[i], 4)) return 0;
    }
    return 1;
}

/* The game's memory table entries ({id, parent, size, alignment}): the render target heaps
 * (0x84, 0x85 under the GPU context), the GPU context's total (entry 3, 3052 MiB) and its free
 * entry (0x0e, ALLOCATION_APP_GPU_FREE, 208.7 MiB, alignment 1). The sizes below are U3's;
 * matching takes id, parent and alignment and a size range (match_entry): U2's and U1's tables
 * have the same entries with other sizes (497 MiB, 2988 MiB, 176.7 / 208.7 MiB). */
static const uint8_t heap_a[24] = {0x84, 0, 0, 0, 6, 0, 0, 0, 0x00, 0x40, 0xbc, 0x08, 0, 0, 0, 0,
                                   0x80, 0,    0, 0, 0, 0, 0, 0};
static const uint8_t heap_b[24] = {0x85, 0, 0, 0, 6, 0, 0, 0, 0x00, 0xbc, 0x10, 0x23, 0, 0, 0, 0,
                                   0x80, 0,    0, 0, 0, 0, 0, 0};
static const uint8_t gpu_total[24] = {3, 0, 0, 0, 2, 0, 0, 0, 0x00, 0x00, 0xc0, 0xbe, 0, 0, 0, 0,
                                      0x00, 0x00, 0x10, 0, 0, 0, 0, 0};
static const uint8_t gpu_free[24] = {0x0e, 0, 0, 0, 6, 0, 0, 0, 0x00, 0x04, 0x0b, 0x0d, 0, 0, 0, 0,
                                     1,    0, 0, 0, 0, 0, 0, 0};
/* The CPU context's total (entry 2, 1536 MiB in U3, 1600 MiB in U1/U2), the area heap 0x85 moves
 * to when the GPU context can't hold the render targets (below). */
static const uint8_t cpu_total[24] = {2, 0, 0, 0, 2, 0, 0, 0, 0x00, 0x00, 0x00, 0x60, 0, 0, 0, 0,
                                      0x00, 0x00, 0x10, 0, 0, 0, 0, 0};
/* The direct memory context's check: movabs rdx, 4608 MiB; xor ecx, ecx; mov rdi, rbx; call. */
static const uint8_t direct_check[16] = {0x48, 0xba, 0, 0, 0, 0x20, 1, 0, 0, 0, 0x31, 0xc9, 0x48, 0x89, 0xdf, 0xe8};
/* The movie textures' sizes in the render target setup and the movie's chroma offset (below). */
static const uint8_t movie_first[7] = {0x44, 0x89, 0xf9, 0x4c, 0x89, 0xc3, 0xe8};
static const uint8_t movie_second[15] = {0x48, 0x8b, 0x8d, 0x18, 0xfd, 0xff, 0xff, 0x4c,
                                         0x8b, 0x85, 0x10, 0xfd, 0xff, 0xff, 0xe8};
static const uint8_t movie_chroma[11] = {0x41, 0x0f, 0xaf, 0xde, 0x83, 0xe3, 0xc0, 0x48, 0x03, 0x5d, 0x80};
/* The same code in the US release (CUSA02320 1.02, as CUSA02344), compiled with other registers:
 * mov r9d, 0x3d; mov ecx, ebx; mov r8d, r13d; call (first luma); mov rcx, [rbp - 0x2e0];
 * mov r8d, r13d; call (second luma); imul esi, ecx; and rsi, rdx; add rsi, [rbp - 0xb0] (chroma
 * offset). The chroma textures (mov ecx, r14d; mov r8d, ebx) are 0x5f and 0xe3 bytes after the
 * first; all three games have the same layout. */
static const uint8_t movie_first_us[12] = {0x41, 0xb9, 0x3d, 0, 0, 0, 0x89, 0xd9, 0x45, 0x89, 0xe8, 0xe8};
static const uint8_t movie_second_us[11] = {0x48, 0x8b, 0x8d, 0x20, 0xfd, 0xff, 0xff, 0x45, 0x89, 0xe8, 0xe8};
static const uint8_t movie_chroma_us[13] = {0x0f, 0xaf, 0xf1, 0x48, 0x21, 0xd6, 0x48,
                                            0x03, 0xb5, 0x50, 0xff, 0xff, 0xff};

/* A memory table entry like `want` (same id, parent and alignment) with a size from half to
 * twice `want`'s. */
static int match_entry(const uint8_t *p, const uint8_t *want) {
    if (memcmp(p, want, 8) || memcmp(p + 16, want + 16, 8)) return 0;
    uint64_t size, wanted;
    memcpy(&size, p + 8, 8);
    memcpy(&wanted, want + 8, 8);
    return size >= wanted / 2 && size <= wanted * 2;
}

/* Uncharted 1 (Bluepoint's code) keeps pointers relative to fixed 2 GiB windows of the CPU area,
 * and its CPU area hands out memory in the order it is asked for: the render target heap, moved
 * there and allocated at boot, pushed the level heaps (allocated later) out of the window (an
 * assert in GenerateOffset; BilalReloaded's port stopped there). The heap's allocation
 * (AllocateEntry(0x85): mov edi, 0x85; xor edx, edx; mov rsi, r12; mov rcx, r12; call) is pointed
 * at a stub that returns the tail of the CPU area instead: start + size - heap, read from the
 * game's own area object. The area is mapped whole at boot and everything else in it is handed
 * out from the start, so the tail stays the heap's and the level heaps keep their place. */
static int u1_tail_heap(uint8_t *code, uint64_t size, uint64_t heap_bytes) {
#ifdef _WIN32
    static const uint8_t site[13] = {0xbf, 0x85, 0, 0, 0, 0x31, 0xd2, 0x4c, 0x89, 0xe6, 0x4c, 0x89, 0xe1};
    uint8_t *call = NULL;
    int sites = 0;
    for (uint64_t i = 0; i + 32 < size; ++i)
        if (code[i] == 0xbf && !memcmp(code + i, site, sizeof(site)) && code[i + 13] == 0xe8) {
            call = code + i + 13;
            ++sites;
        }
    /* The area getters: two of `lea rax, [rip + d]; mov rax, [rax]; ret`, then the CPU area's
     * `lea rax, [rip + d]; ret`, 16 bytes apart. */
    const uint8_t *area = NULL;
    int getters = 0;
    for (uint64_t i = 0; i + 0x30 < size; ++i) {
        const uint8_t *q = code + i;
        if (q[0] != 0x48 || q[1] != 0x8d || q[2] != 0x05 || q[7] != 0x48 || q[8] != 0x8b || q[9] != 0x00 ||
            q[10] != 0xc3)
            continue;
        const uint8_t *r = q + 0x10, *t = q + 0x20;
        if (r[0] != 0x48 || r[1] != 0x8d || r[2] != 0x05 || r[7] != 0x48 || r[8] != 0x8b || r[9] != 0x00 ||
            r[10] != 0xc3 || t[0] != 0x48 || t[1] != 0x8d || t[2] != 0x05 || t[7] != 0xc3)
            continue;
        int32_t d;
        memcpy(&d, t + 3, 4);
        area = t + 7 + d;
        ++getters;
    }
    if (sites != 1 || getters != 1) {
        /* The US release (CUSA02320, as CUSA02344) inlines the entry lookup: cmp reg, 0x85; ...;
         * lea rsi, [rsp + 0x80]; call Allocate. Its CPU area is the one named "Game Direct
         * Onion" when it is set up (lea of the area object, then lea of the name). */
        static const uint8_t alloc_us[9] = {0x48, 0x8d, 0xb4, 0x24, 0x80, 0, 0, 0, 0xe8};
        static const char onion[] = "Game Direct Onion";
        call = NULL;
        area = NULL;
        sites = getters = 0;
        for (uint64_t i = 0; i + 0x60 < size; ++i) {
            const uint8_t *q = code + i;
            if (q[0] != 0x81 || q[1] < 0xf8 || memcmp(q + 2, "\x85\0\0\0", 4)) continue;
            for (int k = 6; k < 0x50; ++k)
                if (!memcmp(q + k, alloc_us, sizeof(alloc_us))) {
                    call = code + i + k + 8;
                    ++sites;
                    break;
                }
        }
        const uint8_t *name = NULL;
        for (uint64_t i = 0; i + sizeof(onion) < size && !name; ++i)
            if (code[i] == 'G' && !memcmp(code + i, onion, sizeof(onion))) name = code + i;
        for (uint64_t i = 0; name && i + 7 < size; ++i) {
            const uint8_t *q = code + i;
            if ((q[0] != 0x48 && q[0] != 0x4c) || q[1] != 0x8d || (q[2] & 0xc7) != 0x05) continue;
            int32_t d;
            memcpy(&d, q + 3, 4);
            if (q + 7 + d != name) continue;
            for (const uint8_t *r = q - 7; r > q - 0x30; --r) /* the area object, loaded just before */
                if ((r[0] == 0x48 || r[0] == 0x4c) && r[1] == 0x8d && (r[2] & 0xc7) == 0x05) {
                    memcpy(&d, r + 3, 4);
                    if (r + 7 + d != name) {
                        area = r + 7 + d;
                        ++getters;
                        break;
                    }
                }
        }
        if (sites != 1 || getters != 1) {
            printf("Render resolution: Uncharted 1's render target heap patch not found (%d sites, %d areas)\n",
                   sites, getters);
            return 0;
        }
    }
    uint8_t *stub = (uint8_t *)alloc_near(code, size);
    if (!stub) return 0;
    /* lea rcx, [rip + area]; mov eax, [rcx]; shl rax, 20; add rax, [rcx + 8]; movabs rdx, heap;
     * sub rax, rdx; ret */
    uint8_t *w = stub;
    *w++ = 0x48; *w++ = 0x8d; *w++ = 0x0d;
    const int32_t to_area = (int32_t)((intptr_t)area - (intptr_t)(w + 4));
    memcpy(w, &to_area, 4); w += 4;
    *w++ = 0x8b; *w++ = 0x01;
    *w++ = 0x48; *w++ = 0xc1; *w++ = 0xe0; *w++ = 0x14;
    *w++ = 0x48; *w++ = 0x03; *w++ = 0x41; *w++ = 0x08;
    *w++ = 0x48; *w++ = 0xba;
    memcpy(w, &heap_bytes, 8); w += 8;
    *w++ = 0x48; *w++ = 0x29; *w++ = 0xd0;
    *w++ = 0xc3;
    DWORD old;
    VirtualProtect(stub, 4096, PAGE_EXECUTE_READ, &old);
    const int32_t rel = (int32_t)((intptr_t)stub - (intptr_t)(call + 5));
    memcpy(call + 1, &rel, 4);
    printf("Render resolution: Uncharted 1's render target heap (%.0f MiB) takes the tail of the CPU area\n",
           heap_bytes / 1048576.0);
    return 1;
#else
    (void)code;
    (void)size;
    (void)heap_bytes;
    return 0;
#endif
}

/* The size BB_RENDER_RES asks for, when the loaded game is one the patch knows (U3: every piece it
 * changes is found, once where it must be unique); otherwise nothing is changed at all. */
static int render_resolution(const uint8_t *code, uint64_t size, uint64_t image_end, unsigned *width,
                             unsigned *height) {
    static int known = -1;
    static unsigned w, h;
    if (known < 0) {
        known = 0;
        const char *env = getenv("BB_RENDER_RES");
        if (!env || !parse_size(env, &w, &h) || w < 640 || h < 360 || w > 7680 || h > 4320) return 0;
        const unsigned asked_w = w, asked_h = h;
        bb_game_size(&w, &h); /* width % 16 (the game asserts it), height % 4 (gpu/shim/bbport_sizes.h) */
        if (w != asked_w || h != asked_h)
            printf("Render resolution: %ux%u asked, the game is patched to %ux%u (width a multiple of 16, height "
                   "of %u)\n", asked_w, asked_h, w, h, bb_render_height_align());
        /* The game's own size needs no patch, unless it draws its scene at a smaller size (runtime_scenesize.c): its
         * pair 2 and scene readers take that size from here (review 2026-11-27b window_scaling W1). */
        if (w == 1920 && h == 1080 && !runtime_scene_own_size) return 0;
        int blocks = 0, direct = 0, first = 0, second = 0, chroma = 0, entries = 0;
        int first_us = 0, second_us = 0, chroma_us = 0;
        for (uint64_t i = 0; i + 200 < size; ++i) {
            const uint8_t *q = code + i;
            if (q[0] == 0xc7 && q[2] == 0x08 && (q[1] == 0x47 || q[1] == 0x40) && match_mode_block(q, q[1])) ++blocks;
            if (q[0] == 0x48 && !memcmp(q, direct_check, 16)) ++direct;
            if (q[0] == 0x44 && !memcmp(q, movie_first, 7)) ++first;
            if (q[0] == 0x48 && !memcmp(q, movie_second, 15)) ++second;
            if (q[0] == 0x41 && !memcmp(q, movie_chroma, 11)) ++chroma;
            if (q[0] == 0x41 && !memcmp(q, movie_first_us, 12)) ++first_us;
            if (q[0] == 0x48 && !memcmp(q, movie_second_us, 11)) ++second_us;
            if (q[0] == 0x0f && !memcmp(q, movie_chroma_us, 13)) ++chroma_us;
        }
        if (first_us == 1 && second_us == 1 && chroma_us == 1) first = second = chroma = 1; /* US */
        const uint8_t *wanted[4] = {heap_a, heap_b, gpu_total, gpu_free};
        int matches[4] = {0, 0, 0, 0};
        for (uint64_t i = size & ~(uint64_t)7; i + 24 <= image_end; i += 8)
            for (int e = 0; e < 4; ++e)
                if (match_entry(code + i, wanted[e])) entries |= 1 << e, ++matches[e];
        if (matches[0] > 1 || matches[1] > 1 || matches[2] > 1 || matches[3] > 1) entries = -1;
        if (!blocks || direct != 1 || first != 1 || second != 1 || chroma != 1 || entries != 15) {
            printf("Render resolution: BB_RENDER_RES is for the Uncharted games, this one is left at "
                   "1920x1080 (%d %d %d %d %d %#x)\n", blocks, direct, first, second, chroma, entries);
            return 0;
        }
        known = 1;
    }
    if (known && width) {
        *width = w;
        *height = h;
    }
    return known;
}

/* BB_RES_SHADOW=first-last (diagnosis): the display config object holds the render size the
 * patch raises (+0x08/+0x0c, set by the startup function whose block is stored through rax). Code
 * that loads its address (lea r64, [rip + object]; indices in address order, the startup
 * function's own left out) is pointed at a copy instead, kept equal to the object by a thread
 * but with 1920x1080: finds the reader that sizes something by the render size. */
static volatile uint8_t *res_shadow_from;
static uint8_t *res_shadow_copy;
#ifdef _WIN32
static DWORD WINAPI res_shadow_thread(LPVOID unused) {
    (void)unused;
    for (;;) {
        memcpy(res_shadow_copy, (const void *)res_shadow_from, 0x100);
        const uint32_t w = 1920, h = 1080;
        memcpy(res_shadow_copy + 8, &w, 4);
        memcpy(res_shadow_copy + 12, &h, 4);
        Sleep(5);
    }
    return 0;
}
#endif
static void res_shadow(uint8_t *code, uint64_t size, const uint8_t *init_block) {
    const char *env = getenv("BB_RES_SHADOW");
    if (!env || !init_block) return;
    char *end;
    const int first = (int)strtol(env, &end, 10), last = *end == '-' ? (int)strtol(end + 1, NULL, 10) : first;
    const uint8_t *object = NULL, *init_lea = NULL;
    for (const uint8_t *q = init_block - 7; q > init_block - 0x40; --q)
        if (q[0] == 0x48 && q[1] == 0x8d && q[2] == 0x05) {
            int32_t d;
            memcpy(&d, q + 3, 4);
            object = q + 7 + d;
            init_lea = q;
            break;
        }
    if (!object) { printf("Render resolution: BB_RES_SHADOW: object not found\n"); return; }
    uint8_t *copy = (uint8_t *)alloc_near(code, size);
    if (!copy) return;
    res_shadow_from = (volatile uint8_t *)object;
    res_shadow_copy = copy;
    int index = 0, patched = 0;
    for (uint64_t i = 0; i + 7 < size; ++i) {
        uint8_t *q = code + i;
        if ((q[0] != 0x48 && q[0] != 0x4c) || q[1] != 0x8d || (q[2] & 0xc7) != 0x05) continue;
        int32_t d;
        memcpy(&d, q + 3, 4);
        if (q + 7 + d != object || q == init_lea) continue;
        if (index >= first && index <= last) {
            const int32_t rel = (int32_t)((intptr_t)copy - (intptr_t)(q + 7));
            memcpy(q + 3, &rel, 4);
            printf("Render resolution: BB_RES_SHADOW %d at %#llx\n", index, (unsigned long long)i);
            ++patched;
        }
        ++index;
    }
#ifdef _WIN32
    if (patched) CreateThread(NULL, 0, res_shadow_thread, NULL, 0, NULL);
#endif
    printf("Render resolution: BB_RES_SHADOW=%s: %d of %d readers use a 1920x1080 copy (object %#llx)\n", env, patched,
           index, (unsigned long long)(object - code));
}

void runtime_patch_resolution(uint8_t *code, uint64_t size, uint64_t image_end) {
    unsigned width, height;
    if (!render_resolution(code, size, image_end, &width, &height)) return;
    float *floats = NULL;
    int blocks = 0, sizes = 0, loads = 0, limits = 0;
    const uint8_t *init_block = NULL;
    /* BB_RENDER_RES_SKIP (diagnosis): pieces left at 1920x1080. 1/2/3 the render size pairs at
     * +0x08/+0x18/+0x24, q the eighth/quarter size, o the output size, v the view setup, m movies,
     * x the aiming crosshair. */
    const char *skip = getenv("BB_RENDER_RES_SKIP");
    if (!skip) skip = "";
    if (*skip) printf("Render resolution: BB_RENDER_RES_SKIP=%s\n", skip);
    for (uint64_t i = 0; i + 200 < size; ++i) {
        if (code[i] != 0xc7 || code[i + 2] != 0x08) continue;
        const uint8_t m = code[i + 1];
        if ((m != 0x47 && m != 0x40) || !match_mode_block(code + i, m)) continue;
        uint8_t *p = code + i;
        if (m == 0x40) init_block = p;
        const uint32_t w8 = width / 8, h4 = height / 4;
        if (!strchr(skip, '1')) { memcpy(p + 7 * 0 + 3, &width, 4); memcpy(p + 7 * 1 + 3, &height, 4); }
        /* Pair 2 (the frame's screen-scale constants, the shadow resolves: scene only) is the scene's size when the
         * game draws its scene at the render size (runtime_scenesize.c). */
        unsigned width2 = width, height2 = height;
        runtime_scenesize_pair2(&width2, &height2);
        if (!strchr(skip, '2')) { memcpy(p + 7 * 3 + 3, &width2, 4); memcpy(p + 7 * 4 + 3, &height2, 4); }
        if (!strchr(skip, '3')) { memcpy(p + 7 * 6 + 3, &width, 4); memcpy(p + 7 * 7 + 3, &height, 4); }
        /* BB_RENDER_RES_ASPECT (diagnosis): the aspect stored with pair 2 (+0x20) and/or pair 3
         * (+0x2c) becomes width / height instead of 16:9. */
        const char *aspect_env = getenv("BB_RENDER_RES_ASPECT");
        if (aspect_env) {
            const float aspect = (float)width / (float)height;
            if (strchr(aspect_env, '2')) memcpy(p + 7 * 5 + 3, &aspect, 4);
            if (strchr(aspect_env, '3')) memcpy(p + 7 * 8 + 3, &aspect, 4);
            printf("Render resolution: BB_RENDER_RES_ASPECT=%s (%.3f)\n", aspect_env, aspect);
        }
        if (!strchr(skip, 'q')) { memcpy(p + 7 * 10 + 3, &w8, 4); memcpy(p + 7 * 11 + 3, &h4, 4); }
        ++blocks;
        /* The output size after it: movabs rax, (1080 << 32) | 1920, or two dword stores. */
        static const uint8_t movabs[10] = {0x48, 0xb8, 0x80, 0x07, 0, 0, 0x38, 0x04, 0, 0};
        const uint64_t packed = ((uint64_t)height << 32) | width;
        for (int j = 84; j < 140 && !strchr(skip, 'o'); ++j) {
            uint8_t *q = p + j;
            if (!memcmp(q, movabs, 10)) {
                memcpy(q + 2, &packed, 8);
                ++sizes;
                break;
            }
            if (q[0] == 0xc7 && q[1] == m && q[2] == 0x38 && q[7] == 0xc7 && q[8] == m && q[9] == 0x3c) {
                uint32_t a, b;
                memcpy(&a, q + 3, 4);
                memcpy(&b, q + 10, 4);
                if (a == 1920 && b == 1080) {
                    memcpy(q + 3, &width, 4);
                    memcpy(q + 10, &height, 4);
                    ++sizes;
                    break;
                }
            }
        }
        /* The view setup's float arguments: vmovss xmm0/xmm1/xmm2, [rip + ...] then jmp. */
        for (int j = 84; j < 200 && !strchr(skip, 'v'); ++j) {
            uint8_t *q = p + j;
            if (q[0] == 0xc5 && q[1] == 0xfa && q[2] == 0x10 && q[3] == 0x05 && !memcmp(q + 8, "\xc5\xfa\x10\x0d", 4) &&
                !memcmp(q + 16, "\xc5\xfa\x10\x15", 4) && q[24] == 0xe9) {
                int32_t d;
                memcpy(&d, q + 4, 4);
                const float *was_w = (const float *)(q + 8 + d);
                memcpy(&d, q + 12, 4);
                const float *was_h = (const float *)(q + 16 + d);
                if (*was_w != 1920.0f || *was_h != 1080.0f) break;
                if (!floats && !(floats = alloc_near(code, size))) break;
                floats[0] = (float)width;
                floats[1] = (float)height;
                int32_t rel = (int32_t)((intptr_t)&floats[0] - (intptr_t)(q + 8));
                memcpy(q + 4, &rel, 4);
                rel = (int32_t)((intptr_t)&floats[1] - (intptr_t)(q + 16));
                memcpy(q + 12, &rel, 4);
                ++loads;
                break;
            }
        }
    }
    /* Movies: the decoder writes 1920x1080 NV12 (pitch 1920, chroma after 1088 rows), which a
     * compute pass converts over the whole screen. The render target setup creates the movie's
     * luma and chroma textures (two sets) from the render size instead, and the movie renderer
     * puts the chroma at width * align64(height) of it; both get the movie's size:
     *  - mov ecx, r15d; mov rbx, r8 (first luma; r15/rbx keep the render size, halved after it
     *    for the chroma and kept for other half-resolution targets: particles) jumps to a stub
     *    passing ecx = 1920, r8d = 1080;
     *  - mov ecx, r15d; mov r8d, ebx (the two chroma textures, 0x57 and 0xe5 bytes further) jump
     *    to stubs passing ecx = 960, r8d = 540;
     *  - mov rcx, [rbp - 0x2e8]; mov r8, [rbp - 0x2f0] (second luma) become mov ecx, 1920;
     *    mov r8d, 1080;
     *  - imul ebx, r14d; and ebx, -64 (chroma offset) becomes mov ebx, 1920 * 1088. */
    int movies = 0;
    {
        int64_t at_first = -1, at_second = -1, at_chroma = -1;
        int n_first = 0, n_second = 0, n_chroma = 0;
        for (uint64_t i = 0; i + 16 < size; ++i) {
            if (code[i] == 0x44 && !memcmp(code + i, movie_first, 7)) at_first = (int64_t)i, ++n_first;
            if (code[i] == 0x48 && !memcmp(code + i, movie_second, 15)) at_second = (int64_t)i, ++n_second;
            if (code[i] == 0x41 && !memcmp(code + i, movie_chroma, 11)) at_chroma = (int64_t)i, ++n_chroma;
        }
        /* The stubs: the last 0x80 bytes of the code segment's zero padding, 0x20 each. */
        const uint64_t stubs = (size - 0x80) & ~(uint64_t)0xf;
        int room = 1;
        for (uint64_t i = stubs; i < stubs + 0x60; ++i) room &= code[i] == 0;
        static const uint8_t chroma_size[6] = {0x44, 0x89, 0xf9, 0x41, 0x89, 0xd8}; /* mov ecx, r15d; mov r8d, ebx */
        const int64_t at_chroma1 = at_first + 0x57, at_chroma2 = at_first + 0xe5;
        if (!strchr(skip, 'm') && n_first == 1 && n_second == 1 && n_chroma == 1 && room && at_first + 0xf0 < (int64_t)size &&
            !memcmp(code + at_chroma1, chroma_size, 6) && !memcmp(code + at_chroma2, chroma_size, 6)) {
            /* A stub at `stub` running `body`, then jumping back to after the 6 bytes at `site`. */
            static const uint8_t luma[14] = {0xb9, 0x80, 0x07, 0, 0,       /* mov ecx, 1920 */
                                             0x4c, 0x89, 0xc3,             /* mov rbx, r8 */
                                             0x41, 0xb8, 0x38, 0x04, 0, 0}; /* mov r8d, 1080 */
            static const uint8_t chroma_args[11] = {0xb9, 0xc0, 0x03, 0, 0,       /* mov ecx, 960 */
                                                    0x41, 0xb8, 0x1c, 0x02, 0, 0}; /* mov r8d, 540 */
            const struct {
                int64_t site;
                const uint8_t *body;
                int len;
            } detours[3] = {{at_first, luma, 14}, {at_chroma1, chroma_args, 11}, {at_chroma2, chroma_args, 11}};
            for (int d = 0; d < 3; ++d) {
                const uint64_t stub = stubs + 0x20 * (uint64_t)d;
                uint8_t *c = code + stub;
                memcpy(c, detours[d].body, (size_t)detours[d].len);
                c[detours[d].len] = 0xe9;
                int32_t rel = (int32_t)((detours[d].site + 6) - (int64_t)(stub + detours[d].len + 5));
                memcpy(c + detours[d].len + 1, &rel, 4);
                uint8_t *site = code + detours[d].site;
                site[0] = 0xe9;
                rel = (int32_t)((int64_t)stub - (detours[d].site + 5));
                memcpy(site + 1, &rel, 4);
                site[5] = 0x90;
            }
            static const uint8_t second_fixed[14] = {0xb9, 0x80, 0x07, 0, 0, 0x66, 0x90,
                                                     0x41, 0xb8, 0x38, 0x04, 0, 0, 0x90};
            memcpy(code + at_second, second_fixed, 14);
            static const uint8_t chroma_fixed[7] = {0xbb, 0x00, 0xe0, 0x1f, 0x00, 0x66, 0x90};
            memcpy(code + at_chroma, chroma_fixed, 7);
            movies = 1;
        }
    }
    /* The US release: the first luma's mov ecx, ebx; mov r8d, r13d (5 bytes), the two chroma
     * textures' 6 bytes and the second luma's 10 (too short for both constants) each jump to a
     * stub in the last 0x80 bytes of the padding; the chroma offset's imul esi, ecx;
     * and rsi, rdx becomes mov esi, 1920 * 1088. */
    if (!movies && !strchr(skip, 'm')) {
        int64_t at_first = -1, at_second = -1, at_chroma = -1;
        int n_first = 0, n_second = 0, n_chroma = 0;
        for (uint64_t i = 0; i + 16 < size; ++i) {
            if (code[i] == 0x41 && !memcmp(code + i, movie_first_us, 12)) at_first = (int64_t)i, ++n_first;
            if (code[i] == 0x48 && !memcmp(code + i, movie_second_us, 11)) at_second = (int64_t)i, ++n_second;
            if (code[i] == 0x0f && !memcmp(code + i, movie_chroma_us, 13)) at_chroma = (int64_t)i, ++n_chroma;
        }
        const uint64_t stubs = (size - 0x80) & ~(uint64_t)0xf;
        int room = 1;
        for (uint64_t i = stubs; i < stubs + 0x80; ++i) room &= code[i] == 0;
        static const uint8_t chroma_size[6] = {0x44, 0x89, 0xf1, 0x41, 0x89, 0xd8}; /* mov ecx, r14d; mov r8d, ebx */
        const int64_t at_luma = at_first + 6, at_chroma1 = at_first + 0x5f, at_chroma2 = at_first + 0xe3;
        if (n_first == 1 && n_second == 1 && n_chroma == 1 && room && at_first + 0xf0 < (int64_t)size &&
            !memcmp(code + at_chroma1, chroma_size, 6) && !memcmp(code + at_chroma2, chroma_size, 6)) {
            static const uint8_t luma[11] = {0xb9, 0x80, 0x07, 0, 0,       /* mov ecx, 1920 */
                                             0x41, 0xb8, 0x38, 0x04, 0, 0}; /* mov r8d, 1080 */
            static const uint8_t chroma_args[11] = {0xb9, 0xc0, 0x03, 0, 0,       /* mov ecx, 960 */
                                                    0x41, 0xb8, 0x1c, 0x02, 0, 0}; /* mov r8d, 540 */
            /* A stub running `body`, then jumping back to after the `len` bytes at `site`. */
            const struct {
                int64_t site;
                int len;
                const uint8_t *body;
            } detours[4] = {{at_luma, 5, luma}, {at_chroma1, 6, chroma_args}, {at_chroma2, 6, chroma_args},
                            {at_second, 10, luma}};
            for (int d = 0; d < 4; ++d) {
                const uint64_t stub = stubs + 0x20 * (uint64_t)d;
                uint8_t *c = code + stub;
                memcpy(c, detours[d].body, 11);
                c[11] = 0xe9;
                int32_t rel = (int32_t)((detours[d].site + detours[d].len) - (int64_t)(stub + 16));
                memcpy(c + 12, &rel, 4);
                uint8_t *site = code + detours[d].site;
                site[0] = 0xe9;
                rel = (int32_t)((int64_t)stub - (detours[d].site + 5));
                memcpy(site + 1, &rel, 4);
                memset(site + 5, 0x90, (size_t)(detours[d].len - 5));
            }
            static const uint8_t chroma_fixed[6] = {0xbe, 0x00, 0xe0, 0x1f, 0x00, 0x90}; /* mov esi, 1920 * 1088 */
            memcpy(code + at_chroma, chroma_fixed, 6);
            movies = 1;
        }
    }
    /* A size limit set next to it (2560x1216): raised if the new size is larger. */
    for (uint64_t i = 0; i + 14 < size; ++i) {
        uint8_t *q = code + i;
        if (q[0] != 0xc7 || q[2] != 0x30 || q[7] != 0xc7 || q[8] != q[1] || q[9] != 0x34) continue;
        uint32_t a, b;
        memcpy(&a, q + 3, 4);
        memcpy(&b, q + 10, 4);
        if (a != 2560 || b != 1216) continue;
        if (width > a) memcpy(q + 3, &width, 4);
        if (height > b) memcpy(q + 10, &height, 4);
        ++limits;
    }
    /* The render target heaps in the game's memory table ({id, parent, size, alignment}: entries
     * 0x84 and 0x85 under the GPU context, 139.8 and 561.1 MiB), sized for 1080p: grown with the
     * pixel count. The context's entries must add up to its total (3052 MiB, entry 3 of the
     * table above it), which grows by as much, and the direct memory the runtime reports
     * (BB_DMEM_MB, 5056 MiB) with it unless it is set. */
    uint8_t *entries[4] = {NULL, NULL, NULL, NULL};
    const uint8_t *wanted[4] = {heap_a, heap_b, gpu_total, gpu_free};
    for (uint64_t i = size & ~(uint64_t)7; i + 24 <= image_end; i += 8)
        for (int e = 0; e < 4; ++e)
            if (!entries[e] && match_entry(code + i, wanted[e])) entries[e] = code + i;
    uint8_t *cpu_entry = NULL;
    for (uint64_t i = size & ~(uint64_t)7; i + 24 <= image_end && !cpu_entry; i += 8)
        if (match_entry(code + i, cpu_total)) cpu_entry = code + i;
    uint64_t grown = 0, heaps[2] = {0, 0}, total = 0, direct_total = 0, free_size = 0, cpu_size = 0;
    int moved = 0;
    const double ratio = (double)width * height / (1920.0 * 1080.0);
    /* Sun shadows "High": heap 0x85 holds a depth array 104 MiB larger, whatever the render size. */
    const uint64_t sun_extra = runtime_sunshadow_extra(code, size);
    /* Above about 3440x1440 the render target heaps don't fit under the GPU context's 4 GiB: heap
     * 0x85, the larger one, moves to the CPU context, whose area has the room (as BilalReloaded's
     * Uncharted port does; on a PC both are the same memory). The CPU context's area is mapped a
     * little larger than its table entry, so it keeps 128 MiB below 4 GiB; the 10% margin
     * shrinks to fit there too. Uncharted 1 takes the heap from the area's tail (u1_tail_heap).
     * BB_RENDER_MOVE_RT=0 keeps the old limit. */
    const char *exe = getenv("BB_EXE");
    const int big = exe && strstr(exe, "big");
    if (entries[0] && entries[1] && entries[2] && entries[3] && cpu_entry && ratio > 1.0 &&
        !(getenv("BB_RENDER_MOVE_RT") && getenv("BB_RENDER_MOVE_RT")[0] == '0')) {
        const uint64_t cap = 4094ull << 20, cpu_cap = 3968ull << 20;
        uint64_t a, b, gpu, free_now;
        memcpy(&a, entries[0] + 8, 8);
        memcpy(&b, entries[1] + 8, 8);
        memcpy(&gpu, entries[2] + 8, 8);
        memcpy(&free_now, entries[3] + 8, 8);
        memcpy(&cpu_size, cpu_entry + 8, 8);
        const double need = (a + b) * (ratio - 1.0) + (double)sun_extra;
        /* Staying may borrow from the GPU context's free entry, but not below 128 MiB: Uncharted 1
         * at 3840x1600 fitted with 63 MiB left and an allocation failed later (assert pData). */
        double fits = (double)(cap > gpu ? cap - gpu : 0) + (double)free_now - 128.0 * 1048576.0;
        /* Sun shadows "High" never borrow: the free entry is what the game's general GPU allocator
         * works from, and Uncharted 3 uses more than 159 MiB of its 209 at start (2026-11-30: with
         * 50 MiB borrowed at 3440x1440 the first frame's allocations failed, assert pData, "GPU Mem
         * F:0"). The heaps and the extra fit in the room under 4 GiB (4 MiB kept for the sizes'
         * rounding), or heap 0x85 moves. */
        if (sun_extra) fits = (double)(cap > gpu ? cap - gpu : 0) - 4.0 * 1048576.0;
        if (need > fits) {
            /* Both areas keep their size modulo 64 MiB (an area that didn't crashed right after
             * the CPU area was mapped, as BilalReloaded found): heap 0x85 grows in whole 64 MiB,
             * and the GPU context's change, which 0x84 absorbs, is a multiple of 64 MiB too. */
            const int64_t mib64 = 64ll << 20;
            int64_t change = (int64_t)(a * (ratio - 1.0) * 1.1) - (int64_t)b;
            change = (change + (change >= 0 ? mib64 - 1 : 0)) / mib64 * mib64;
            const uint64_t grow_a = (uint64_t)((int64_t)b + change);
            const uint64_t gpu_new = (uint64_t)((int64_t)gpu + change);
            uint64_t b_new = 0;
            for (double margin = 1.1; margin >= 0.999; margin -= 0.025) {
                b_new = ((uint64_t)(b * (1.0 + (ratio - 1.0) * margin)) + sun_extra + (uint64_t)mib64 - 1) &
                        ~((uint64_t)mib64 - 1);
                if (cpu_size + b_new <= cpu_cap) break;
            }
            /* Uncharted 1 takes the heap from the tail of the CPU area (u1_tail_heap); without
             * the patch it keeps the old limit. */
            if (gpu_new <= cap && cpu_size + b_new <= cpu_cap && (big || u1_tail_heap(code, size, b_new))) {
                entries[1][4] = 5; /* parent: the CPU context */
                heaps[0] = a + grow_a;
                heaps[1] = b_new;
                memcpy(entries[0] + 8, &heaps[0], 8);
                memcpy(entries[1] + 8, &heaps[1], 8);
                memcpy(entries[2] + 8, &gpu_new, 8);
                cpu_size += b_new;
                memcpy(cpu_entry + 8, &cpu_size, 8);
                grown = gpu_new + b_new - gpu; /* what the direct memory gains */
                total = gpu_new;
                free_size = free_now;
                moved = 1;
                if (sun_extra) runtime_sunshadow_heap(1);
            }
        }
    }
    if (!moved && entries[0] && entries[1] && entries[2] && entries[3] && ratio > 1.0) {
        /* The engine keeps the GPU context's size in 32 bits (its arena wraps around past 4 GiB),
         * so the total stays below 4096 MiB: the 10% margin shrinks to fit, and growth beyond that
         * comes out of the free entry. Sizes in whole 2 MiB, the unit the areas are allocated in. */
        const uint64_t mib2 = 0x1fffff, cap = 4094ull << 20;
        memcpy(&heaps[0], entries[0] + 8, 8);
        memcpy(&heaps[1], entries[1] + 8, 8);
        memcpy(&total, entries[2] + 8, 8);
        memcpy(&free_size, entries[3] + 8, 8);
        const double need = (heaps[0] + heaps[1]) * (ratio - 1.0);
        const uint64_t room = cap > total ? cap - total : 0;
        double margin = 1.1;
        if (need * margin > (double)room) margin = need > 0 ? (double)room / need : 1.0;
        if (margin < 1.0) margin = 1.0;
        /* Sun shadows "High": heap 0x85 gets the extra on top of its growth with the pixel count,
         * out of the room under 4 GiB only, never out of the free entry (see the move above; 4 MiB
         * kept for the rounding). Where the room is short the heaps' margins shrink for it, heap
         * 0x85's first (it also holds the shadow arrays, 98 MiB that do not grow with the render
         * size, so growing it with the pixel count alone leaves room). If the heaps at their plain
         * sizes and the extra don't fit, the sun shadows keep their size. */
        double margins[2] = {margin, margin};
        int sun_fits = 0;
        if (sun_extra) {
            const double scaled[2] = {heaps[0] * (ratio - 1.0), heaps[1] * (ratio - 1.0)};
            const double usable = (double)room - (double)sun_extra - 4.0 * 1048576.0;
            if (scaled[0] + scaled[1] <= usable) {
                sun_fits = 1;
                if (scaled[0] * margin + scaled[1] * margin > usable) {
                    margins[1] = scaled[1] > 0 ? (usable - scaled[0] * margin) / scaled[1] : 1.0;
                    if (margins[1] < 1.0) {
                        margins[1] = 1.0;
                        margins[0] = scaled[0] > 0 ? (usable - scaled[1]) / scaled[0] : 1.0;
                    }
                }
            }
        }
        uint64_t grow[2];
        for (int e = 0; e < 2; ++e) {
            grow[e] = ((uint64_t)(heaps[e] * (ratio - 1.0) * margins[e]) + mib2) & ~mib2;
            grown += grow[e];
        }
        if (sun_fits) {
            grow[1] += sun_extra;
            grown += sun_extra;
        }
        uint64_t borrowed = 0;
        if (grown > room) {
            borrowed = grown - room;
            if (borrowed + (4ull << 20) > free_size) { /* does not fit: grow as far as it does */
                const uint64_t short_by = borrowed + (4ull << 20) - free_size;
                borrowed -= short_by < borrowed ? short_by : borrowed;
                grown = room + borrowed;
                const uint64_t a = ((uint64_t)((double)grown * heaps[0] / (heaps[0] + heaps[1]))) & ~mib2;
                grow[0] = a;
                grow[1] = (grown - a) & ~mib2;
                grown = grow[0] + grow[1];
                borrowed = grown > room ? grown - room : 0;
                printf("Render resolution: not enough GPU memory under 4 GiB for this size, the render "
                       "target heaps grow %.0f MiB short\n", (need - (double)grown) / 1048576.0);
            }
            free_size -= borrowed;
            memcpy(entries[3] + 8, &free_size, 8);
        }
        for (int e = 0; e < 2; ++e) {
            heaps[e] += grow[e];
            memcpy(entries[e] + 8, &heaps[e], 8);
        }
        if (sun_extra) runtime_sunshadow_heap(sun_fits);
        grown -= borrowed; /* the part that enlarges the context */
        total += grown;
        memcpy(entries[2] + 8, &total, 8);
    }
    if (grown) {
        /* The direct memory context holding them is checked against a constant in the memory map
         * setup: movabs rdx, 4608 MiB; xor ecx, ecx; mov rdi, rbx; call ValidateContext, followed
         * by the next context's mov edx, 512 MiB. */
        for (uint64_t i = 0; i + 64 < size; ++i) {
            if (memcmp(code + i, direct_check, 16)) continue;
            uint64_t expected;
            memcpy(&expected, code + i + 2, 8);
            expected += grown;
            memcpy(code + i + 2, &expected, 8);
            direct_total = expected;
            break;
        }
        if (!getenv("BB_DMEM_MB")) {
            char dmem[48];
            snprintf(dmem, sizeof(dmem), "BB_DMEM_MB=%llu", 5056ull + (grown >> 20) + 256);
#ifdef _WIN32
            _putenv(dmem);
#else
            putenv(strdup(dmem));
#endif
        }
    }
    /* U3's aiming crosshair is scaled by width * 2/3 / 1280 and height * 2/3 / 720 from the
     * display config's render size: 1 at 1080p, an oval 1.8 x 1.3 too big above it. Its lea of
     * the config points at a fixed 1920x1080 instead (only +0x08/+0x0c are read through it).
     * EU and US; BB_RENDER_RES_SKIP=x leaves it. */
    static const uint8_t crosshair[] = {0x8b, 0x48, 0x08, 0x8b, 0x40, 0x0c, 0xc5, 0xf8, 0x57, 0xc0, 0xc4, 0xe1, 0xfa,
                                        0x2a, 0xc9, 0xc5, 0xfa, 0x10, 0x15};
    int crosshairs = 0;
    uint32_t *fixed_size = NULL;
    for (uint64_t i = 0; i + 40 < size && !strchr(skip, 'x'); ++i) {
        uint8_t *q = code + i;
        if (q[0] != 0x48 || q[1] != 0x8d || q[2] != 0x05 || memcmp(q + 7, crosshair, sizeof(crosshair))) continue;
        int32_t d;
        memcpy(&d, q + 26, 4);
        const float *scale = (const float *)(q + 30 + d);
        if (scale[0] < 0.666f || scale[0] > 0.667f || scale[1] != 1280.0f || scale[2] != 720.0f) continue;
        if (!fixed_size && !(fixed_size = (uint32_t *)alloc_near(code, size))) break;
        fixed_size[2] = 1920;
        fixed_size[3] = 1080;
        const int32_t rel = (int32_t)((intptr_t)fixed_size - (intptr_t)(q + 7));
        memcpy(q + 3, &rel, 4);
        ++crosshairs;
    }
    if (crosshairs) printf("Render resolution: aiming crosshair kept at its 1080p size (%d)\n", crosshairs);
    res_shadow(code, size, init_block);
    if (blocks > 0) runtime_scenesize_patch(code, size);
    runtime_render_resolution = blocks > 0;
    if (runtime_render_resolution) {
        runtime_render_width = width;
        runtime_render_height = height;
    }
    printf("Render resolution: %ux%u (%d display modes, %d output sizes, %d view setups, %d limits patched, movies %s, "
           "render target heaps %.1f + %.1f MiB%s, GPU memory %.1f MiB (%.1f free), direct %.1f MiB, BB_DMEM_MB %s)\n",
           width, height, blocks, sizes, loads, limits, movies ? "1920x1080" : "not patched", heaps[0] / 1048576.0, heaps[1] / 1048576.0,
           moved ? " (0x85 in the CPU context)" : "", total / 1048576.0, free_size / 1048576.0, direct_total / 1048576.0, getenv("BB_DMEM_MB") ? getenv("BB_DMEM_MB") : "unset");
}

/* PROTOTYPE (DLSS rework 7, BB_PROJECTION_JITTER=1, off by default): the upscaler's sub-pixel jitter in the game's
 * own projection, as the inFAMOUS Second Son port does it (idea from Liondarkz/issn_pc), instead of a viewport
 * offset on the scene's draws. Uncharted 1, 2 and 3, versions 1.00 and 1.02 (the game programs are the same in every
 * region); the code is recognised by its bytes, nothing happens in any other program.
 *
 * Each game's render camera update (rbx = the camera) builds the projection rows (row vectors: clip = view * P) in
 * four registers, stores them at [rbx+0x90..0xc0] and joins at one instruction (a load of the view matrix's first
 * row from [rbx+0x50]) for view x projection, then view x a second projection whose third row waits on the stack
 * (U2, U3) or is a constant loaded later (U1); the inverse is taken from [rbx+0x90..] afterwards. At the join a
 * stub adds (x, y, 0, 0) from a slot to the third row (register, stored copy, the second projection's): clip x, y
 * += offset * view z, a shift of the whole picture by that offset in NDC. Perspective cameras whose aspect field is
 * not 1 only: orthographic ones (sun shadows) and square ones (cube faces, spot shadow maps, U1's flashlight) keep
 * their projection; a reflection camera with the screen's aspect is jittered too.
 * The slot is written by the GPU thread once per shown frame (TemporalUpscaler::OnFrameStart); the game builds its
 * camera ahead of the frame drawn, so the jitter a frame really used is read back from the velocity pass's constants
 * (CameraMotion::OnVelocityConstants). */
float *runtime_projection_jitter_slot;
/* The game side's cycle: the GPU side publishes it (table: up to 128 entries of four floats, x, y, 0, 0, in the
 * projection's units; phases: how many), and every camera build takes table[frame % phases] by the game's own frame
 * number (frame: KickJob's lastFrameNumber, see pj_emit_phase). Null: not available (then the slot, as above). */
float *runtime_projection_jitter_table;
volatile uint32_t *runtime_projection_jitter_phases;
const volatile uint32_t *runtime_projection_jitter_frame;
/* Set by the GPU side: 1 on NVIDIA's driver, 0 on another, -1 not known yet (no longer decides the projection jitter). */
int runtime_gpu_nvidia = -1;
/* Which game's program was recognised when the code was patched (1, 2, 3; 0: none / not yet): read by the GPU side. */
int runtime_uncharted_game;
/* KickJob's lastFrameNumber (the number of the last frame whose draw script was kicked), whatever
 * BB_PROJECTION_JITTER says; NULL: not found. Read by the low latency log (probe.c, game_frame_start). */
const volatile uint64_t *runtime_draw_frame_number;
/* g_frameState.m_frameCount, the game's own frame number (+1 per frame in its main loop, the number it passes as its
 * flip argument); NULL: not found. Set by probe.c (install_game_frame_start) before the game runs; read by the low
 * latency mode and by the reports that name the game frame (bbgpu_game_frame_text). */
const volatile uint64_t *runtime_game_frame_count;

typedef struct {
    const char *name;
    uint64_t start;        /* the camera update */
    uint8_t start_bytes[12];
    uint64_t join;         /* the 5-byte load of [rbx+0x50] after the projection is stored */
    uint8_t join_bytes[10];
    uint32_t ortho;        /* [rbx + ortho] != 0: orthographic */
    uint32_t aspect;       /* [rbx + aspect]: the aspect field (1: a square camera) */
    uint8_t row;           /* xmm register of the projection's third row at the join (< 8) */
    int32_t stack_row;     /* [rbp + stack_row]: the second projection's third row, or 0 */
    uint64_t const_row;    /* or: its 8-byte load into xmm8 from a rip-relative constant (c5 78 28 05 rel32), or 0 */
    uint64_t frame_site;   /* the game's draw script frame check (drawscript.cpp KickJob): mov rax, [rip + lastFrameNumber]; inc rax */
} ProjectionJitterGame;

static const ProjectionJitterGame projection_jitter_games[] = {
    {"Uncharted 1 1.02", 0x2c9660, {0x55, 0x48, 0x89, 0xe5, 0x53, 0x48, 0x81, 0xec, 0xc8, 0x00, 0x00, 0x00},
     0x2c9c0a, {0xc5, 0xf8, 0x28, 0x63, 0x50, 0xc5, 0xf8, 0x28, 0x6b, 0x60}, 0x2a4, 0x290, 1, 0, 0x2c9d79, 0xf1d02},
    {"Uncharted 2 1.02", 0x9dc750, {0x55, 0x48, 0x89, 0xe5, 0x53, 0x48, 0x81, 0xec, 0x28, 0x01, 0x00, 0x00},
     0x9dcd4e, {0xc5, 0xf8, 0x28, 0x43, 0x50, 0xc4, 0xe3, 0x79, 0x04, 0xc8}, 0x280, 0x250, 2, -0x120, 0, 0x4b91d1},
    {"Uncharted 3 1.02", 0x11c0d30, {0x55, 0x48, 0x89, 0xe5, 0x53, 0x48, 0x81, 0xec, 0x08, 0x01, 0x00, 0x00},
     0x11c1823, {0xc5, 0xf8, 0x28, 0x43, 0x50, 0xc4, 0xe3, 0x79, 0x04, 0xc8}, 0x268, 0x250, 7, -0x110, 0, 0xc19172},
    /* Version 1.00: U1 and U2 as 1.02 at other addresses; U3 compiled with other registers. */
    {"Uncharted 1 1.00", 0x2c9070, {0x55, 0x48, 0x89, 0xe5, 0x53, 0x48, 0x81, 0xec, 0xc8, 0x00, 0x00, 0x00},
     0x2c961a, {0xc5, 0xf8, 0x28, 0x63, 0x50, 0xc5, 0xf8, 0x28, 0x6b, 0x60}, 0x2a4, 0x290, 1, 0, 0x2c9789, 0xf1c42},
    {"Uncharted 2 1.00", 0x3e2c50, {0x55, 0x48, 0x89, 0xe5, 0x53, 0x48, 0x81, 0xec, 0x28, 0x01, 0x00, 0x00},
     0x3e324d, {0xc5, 0xf8, 0x28, 0x43, 0x50, 0xc4, 0xe3, 0x79, 0x04, 0xc8}, 0x280, 0x250, 2, -0x120, 0, 0x1d2913},
    {"Uncharted 3 1.00", 0x80a2f0, {0x55, 0x48, 0x89, 0xe5, 0x53, 0x48, 0x81, 0xec, 0x08, 0x01, 0x00, 0x00},
     0x80af1b, {0xc5, 0xf8, 0x28, 0x43, 0x50, 0xc4, 0xe3, 0x79, 0x04, 0xc8}, 0x268, 0x250, 5, -0x110, 0, 0x3b2cca},
};

#ifdef _WIN32
/* The stub's test: jumps to the skip label (its two rel8 bytes are returned for fixing up) unless the camera is a
 * perspective one whose aspect is not 1. */
static uint8_t *pj_emit_test(uint8_t *c, const ProjectionJitterGame *g, uint8_t **skip1, uint8_t **skip2) {
    const float lo = 0.995f, hi = 1.005f;
    *c++ = 0x80; *c++ = 0xbb; memcpy(c, &g->ortho, 4); c += 4; *c++ = 0x00;  /* cmp byte [rbx+ortho], 0 */
    *c++ = 0x0f; *c++ = 0x85; *skip1 = c; c += 4;                            /* jne skip (rel32) */
    *c++ = 0x81; *c++ = 0xbb; memcpy(c, &g->aspect, 4); c += 4; memcpy(c, &lo, 4); c += 4; /* cmp dword [rbx+aspect], 0.995 */
    *c++ = 0x72; uint8_t *apply = c++;                                       /* jb apply */
    *c++ = 0x81; *c++ = 0xbb; memcpy(c, &g->aspect, 4); c += 4; memcpy(c, &hi, 4); c += 4; /* cmp dword [rbx+aspect], 1.005 */
    *c++ = 0x0f; *c++ = 0x86; *skip2 = c; c += 4;                            /* jbe skip (square; rel32) */
    *apply = (uint8_t)(c - (apply + 1));
    return c;
}

static uint8_t *pj_rel(uint8_t *c, const void *target) {
    const int32_t rel = (int32_t)((intptr_t)target - (intptr_t)(c + 4));
    memcpy(c, &rel, 4);
    return c + 4;
}

/* rdx = the address of this build's jitter, table[frame % phases] (rdx is saved by the caller of this emission, rax
 * here). The frame number is the one the game's draw script job of this frame was kicked with (drawscript.cpp KickJob:
 * lastFrameNumber, which the game itself asserts steps by exactly 1 per frame). */
static uint8_t *pj_emit_phase(uint8_t *c, const uint8_t *frame, const uint32_t *phases, const float *table) {
    const uint32_t frame32 = (uint32_t)(uintptr_t)frame, table32 = (uint32_t)(uintptr_t)table;
    *c++ = 0x50;                                                          /* push rax */
    *c++ = 0x8b; *c++ = 0x04; *c++ = 0x25; memcpy(c, &frame32, 4); c += 4; /* mov eax, [frame] */
    *c++ = 0x31; *c++ = 0xd2;                                             /* xor edx, edx */
    *c++ = 0xf7; *c++ = 0x35; c = pj_rel(c, phases);                      /* div dword [phases] */
    *c++ = 0xc1; *c++ = 0xe2; *c++ = 0x04;                                /* shl edx, 4 */
    *c++ = 0x48; *c++ = 0x81; *c++ = 0xc2; memcpy(c, &table32, 4); c += 4; /* add rdx, table */
    *c++ = 0x58;                                                          /* pop rax */
    return c;
}

/* The stub page (8 KiB, executable): within rel32 of the whole image (the join sites jump to it, it jumps back) and
 * wholly below 2 GiB (the stub addresses the game's frame number and the cycle table with 32-bit absolute
 * displacements). Taken by runtime_reserve_projection_jitter right after the image is mapped, before the GPU starts:
 * a player's Radeon (RX 7800 XT, driver 2.0.416) had taken every 64 KiB step of the 1.8 GiB above the image by the
 * time the patch ran (image at 0xb600000 and 0xbc00000), so the projection jitter was never installed there. */
static uint8_t *pj_page;
static char pj_page_why[160];
#define PJ_PAGE 8192u
#define PJ_LIMIT UINT64_C(0x7fff0000) /* the page's end stays below 2 GiB */

/* Free / reserved / committed address space between the image's end and the 2 GiB limit (why no page was found). */
static void pj_describe(uintptr_t from, char *out, size_t out_size) {
    uint64_t free_bytes = 0, reserved = 0, committed = 0, largest_free = 0;
    MEMORY_BASIC_INFORMATION mbi;
    for (uintptr_t at = from; at < PJ_LIMIT && VirtualQuery((void *)at, &mbi, sizeof(mbi)) == sizeof(mbi);) {
        const uintptr_t end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
        const uint64_t n = (end > PJ_LIMIT ? PJ_LIMIT : end) - at;
        if (mbi.State == MEM_FREE) { free_bytes += n; if (n > largest_free) largest_free = n; }
        else if (mbi.State == MEM_RESERVE) reserved += n;
        else committed += n;
        if (end <= at) break;
        at = end;
    }
    snprintf(out, out_size, "from %#llx to 2 GiB: %llu MiB reserved, %llu MiB in use, %llu MiB free (largest %llu KiB)",
             (unsigned long long)from, (unsigned long long)(reserved >> 20), (unsigned long long)(committed >> 20),
             (unsigned long long)(free_bytes >> 20), (unsigned long long)(largest_free >> 10));
}

/* BB_TEST_TAKE_NEAR_IMAGE (test only, off by default): takes every free 64 KiB block between the image and 2 GiB, as
 * the Radeon driver had: "after" = once the page is reserved (the driver starting after it, as now), "before" = first
 * (the order of 0.3.6.57 and before, where the page was looked for at patch time, after the GPU had started). */
static void pj_take_near_image(uintptr_t from) {
    uint64_t taken = 0;
    MEMORY_BASIC_INFORMATION mbi;
    for (uintptr_t at = (from + 0xffff) & ~(uintptr_t)0xffff; at < PJ_LIMIT && VirtualQuery((void *)at, &mbi, sizeof(mbi)) == sizeof(mbi);) {
        const uintptr_t end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
        if (mbi.State == MEM_FREE) {
            const uintptr_t stop = end > PJ_LIMIT ? (uintptr_t)PJ_LIMIT : end;
            if (stop > at && VirtualAlloc((void *)at, stop - at, MEM_RESERVE, PAGE_NOACCESS)) taken += stop - at;
        }
        if (end <= at) break;
        at = (end + 0xffff) & ~(uintptr_t)0xffff;
    }
    printf("Test: BB_TEST_TAKE_NEAR_IMAGE: %llu MiB between the image and 2 GiB taken\n", (unsigned long long)(taken >> 20));
}
#endif

void runtime_reserve_projection_jitter(unsigned char *image, uint64_t size) {
#ifdef _WIN32
    const char *env = getenv("BB_PROJECTION_JITTER");
    if (env && env[0] == '0') return;
    const char *take = getenv("BB_TEST_TAKE_NEAR_IMAGE");
    const uintptr_t start = (uintptr_t)image, from = (start + size + 0xffff) & ~(uintptr_t)0xffff;
    if (take && !strcmp(take, "before")) pj_take_near_image(from);
    for (uintptr_t at = from; at + PJ_PAGE <= PJ_LIMIT && at + PJ_PAGE - start < UINT64_C(0x7ff00000) && !pj_page; at += 1u << 16)
        pj_page = VirtualAlloc((void *)at, PJ_PAGE, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!pj_page) pj_describe(from, pj_page_why, sizeof(pj_page_why));
    if (take && !strcmp(take, "after")) pj_take_near_image(from);
#else
    (void)image; (void)size;
#endif
}

void runtime_patch_projection_jitter(uint8_t *code, uint64_t size) {
    /* On by default for a recognised game program, with every GPU (NVIDIA; from 0.3.6.57 AMD and Intel too, where the
     * vertex shaders keep their jitter code and are given no offset while the projection carries the jitter).
     * BB_PROJECTION_JITTER=0: off. Whenever it is not installed the upscaler jitters as before, with its fixes. */
#ifdef _WIN32
    for (unsigned i = 0; i < sizeof(projection_jitter_games) / sizeof(projection_jitter_games[0]); ++i) {
        const ProjectionJitterGame *t = &projection_jitter_games[i];
        if (size >= t->join + 0x400 && !memcmp(code + t->start, t->start_bytes, sizeof(t->start_bytes)) &&
            !memcmp(code + t->join, t->join_bytes, sizeof(t->join_bytes))) {
            runtime_uncharted_game = t->name[10] - '0'; /* "Uncharted N ..." */
            const uint8_t *s = t->frame_site && t->frame_site + 10 <= size ? code + t->frame_site : NULL;
            if (s && s[0] == 0x48 && s[1] == 0x8b && s[2] == 0x05 && s[7] == 0x48 && s[8] == 0xff && s[9] == 0xc0) {
                int32_t rel; /* mov rax, [rip + lastFrameNumber]; inc rax */
                memcpy(&rel, s + 3, 4);
                runtime_draw_frame_number = (const volatile uint64_t *)(s + 7 + rel);
            }
        }
    }
#endif
    const char *env = getenv("BB_PROJECTION_JITTER");
    if (env && env[0] == '0') {
        printf("Projection jitter: off (BB_PROJECTION_JITTER=0): the upscaler jitter and its fixes as in 0.3.6.57\n");
        return;
    }
#ifdef _WIN32
    const ProjectionJitterGame *g = NULL;
    for (unsigned i = 0; i < sizeof(projection_jitter_games) / sizeof(projection_jitter_games[0]) && !g; ++i) {
        const ProjectionJitterGame *t = &projection_jitter_games[i];
        static const uint8_t const_load[4] = {0xc5, 0x78, 0x28, 0x05}; /* vmovaps xmm8, [rip + rel32] */
        if (size >= t->join + 0x400 && !memcmp(code + t->start, t->start_bytes, sizeof(t->start_bytes)) &&
            !memcmp(code + t->join, t->join_bytes, sizeof(t->join_bytes)) &&
            (!t->const_row || !memcmp(code + t->const_row, const_load, sizeof(const_load))))
            g = t;
    }
    if (!g) {
        printf("Projection jitter: not a known game program (Uncharted 1, 2, 3 versions 1.00 and 1.02): the upscaler "
               "jitter and its fixes as in 0.3.6.57\n");
        return;
    }
    /* The stubs, and the slot at +0x800: the page reserved when the image was mapped (runtime_reserve_projection_jitter),
     * within rel32 of the code and below 2 GiB. */
    uint8_t *page = pj_page;
    if (!page) {
        printf("Projection jitter: no free memory within reach of the game code below 2 GiB when the image was mapped "
               "(%s): the upscaler jitter and its fixes as in 0.3.6.57\n", pj_page_why[0] ? pj_page_why : "not reserved");
        return;
    }
    if ((uintptr_t)page + PJ_PAGE - (uintptr_t)code >= UINT64_C(0x7ff00000)) {
        printf("Projection jitter: the page reserved at %p is out of rel32 reach of the code at %p: the upscaler jitter "
               "and its fixes as in 0.3.6.57\n", (void *)page, (void *)code);
        return;
    }
    float *slot = (float *)(page + 0x800);
    uint8_t *c = page, *skip1, *skip2;
    const uint8_t r = g->row;
    c = pj_emit_test(c, g, &skip1, &skip2);
    /* The jitter of this build, addressed by rdx (saved on the stack: the function's frame is allocated down to rsp,
     * nothing of it lies below; the flags are dead here, the test above already changed them).
     * Game side (the default): the game's own frame number decides it: table[frame % phases]. The frame number is the
     * one the game's draw script job of this frame was kicked with (drawscript.cpp KickJob: lastFrameNumber, which the
     * game itself asserts steps by exactly 1 per frame); every camera build of a frame reads it, whatever job thread
     * builds it and in whatever order (0.3.6.57 stepped the phase after the build of one "frame clock" camera, which
     * the game's job threads sometimes built before other cameras of its frame or after the first of the next: two
     * frames with one jitter, the upscaler told another; on a Radeon in more than half the frames).
     * BB_PROJECTION_JITTER_GAME=0, or a game program whose frame check is not found: the slot, one value per shown
     * frame written by the upscaler (as before 0.3.6.57's game side). */
    uint32_t *phases = (uint32_t *)(page + 0x814);
    float *table = (float *)(page + 0x1000);
    const char *game_env = getenv("BB_PROJECTION_JITTER_GAME");
    const uint8_t *frame_site = g->frame_site ? code + g->frame_site : NULL;
    const uint8_t *frame = NULL;
    if (frame_site && frame_site[0] == 0x48 && frame_site[1] == 0x8b && frame_site[2] == 0x05 && frame_site[7] == 0x48 &&
        frame_site[8] == 0xff && frame_site[9] == 0xc0) { /* mov rax, [rip + lastFrameNumber]; inc rax */
        int32_t rel;
        memcpy(&rel, frame_site + 3, 4);
        frame = frame_site + 7 + rel;
    }
    const char *fade_env = getenv("BB_JITTER_FADE"); /* a value per frame from the upscaler: the slot */
    const int game_on = !(game_env && game_env[0] == '0') && !(fade_env && fade_env[0] == '1') && frame &&
                        (uintptr_t)(frame + 8) < 0x7fffffffu && (uintptr_t)(page + 0x2000) < 0x7fffffffu;
    *phases = 1; /* table[0] = 0: no jitter until the upscaler writes the cycle */
    const uint32_t slot32 = (uint32_t)(uintptr_t)slot;
    *c++ = 0x52;                                                              /* push rdx */
    if (game_on) {
        c = pj_emit_phase(c, frame, phases, table);
    } else {
        *c++ = 0xba; memcpy(c, &slot32, 4); c += 4;                           /* mov edx, slot */
    }
    *c++ = 0xc5; *c++ = (uint8_t)(0x80 | ((~r & 15) << 3)); *c++ = 0x58; *c++ = (uint8_t)((r << 3) | 2); /* vaddps xmmR, xmmR, [rdx] */
    *c++ = 0xc5; *c++ = 0xf8; *c++ = 0x29; *c++ = (uint8_t)(0x83 | (r << 3));
    *c++ = 0xb0; *c++ = 0x00; *c++ = 0x00; *c++ = 0x00;                   /* vmovaps [rbx+0xb0], xmmR */
    if (g->stack_row) {
        *c++ = 0xc5; *c++ = 0xf8; *c++ = 0x28; *c++ = 0x85; memcpy(c, &g->stack_row, 4); c += 4; /* vmovaps xmm0, [rbp+d] */
        *c++ = 0xc5; *c++ = 0xf8; *c++ = 0x58; *c++ = 0x02;                                      /* vaddps xmm0, xmm0, [rdx] */
        *c++ = 0xc5; *c++ = 0xf8; *c++ = 0x29; *c++ = 0x85; memcpy(c, &g->stack_row, 4); c += 4; /* vmovaps [rbp+d], xmm0 */
    }
    *c++ = 0x5a;                                                              /* pop rdx */
    pj_rel(skip1, c);
    pj_rel(skip2, c);
    memcpy(c, g->join_bytes, 5); c += 5;                                  /* the replaced load */
    *c++ = 0xe9; c = pj_rel(c, code + g->join + 5);                       /* jmp back */
    if ((size_t)(c - page) > 0x800) { /* the slot follows at +0x800 */
        printf("Projection jitter: stub too long (%zu bytes): the upscaler jitter and its fixes as in 0.3.6.57\n",
               (size_t)(c - page));
        return;
    }
    uint8_t *load = NULL, *stub = NULL;
    if (g->const_row) {
        /* The second projection's third row is a constant loaded into xmm8: the load, then the same test and add
         * (at +0xd00: free up to the cycle table at +0x1000). */
        stub = (c = page + 0xd00);
        load = code + g->const_row;
        int32_t rel;
        memcpy(&rel, load + 4, 4);
        *c++ = 0xc5; *c++ = 0x78; *c++ = 0x28; *c++ = 0x05; c = pj_rel(c, load + 8 + rel); /* vmovaps xmm8, [constant] */
        c = pj_emit_test(c, g, &skip1, &skip2);
        *c++ = 0x52;                                                                         /* push rdx */
        if (game_on) {
            c = pj_emit_phase(c, frame, phases, table);
        } else {
            *c++ = 0xba; memcpy(c, &slot32, 4); c += 4;                                      /* mov edx, slot */
        }
        *c++ = 0xc5; *c++ = 0x38; *c++ = 0x58; *c++ = 0x02;                                  /* vaddps xmm8, xmm8, [rdx] */
        *c++ = 0x5a;                                                                         /* pop rdx */
        pj_rel(skip1, c);
        pj_rel(skip2, c);
        *c++ = 0xe9; c = pj_rel(c, load + 8);                                               /* jmp back */
        if ((size_t)(c - page) > 0x1000) {
            printf("Projection jitter: second stub too long: the upscaler jitter and its fixes as in 0.3.6.57\n");
            return;
        }
    }
    /* Both stubs are written: the game code jumps to them. */
    uint8_t *site = code + g->join;
    site[0] = 0xe9;
    pj_rel(site + 1, page);
    if (load) {
        load[0] = 0xe9;
        pj_rel(load + 1, stub);
        load[5] = 0x0f; load[6] = 0x1f; load[7] = 0x00;                                     /* 3-byte nop */
    }
    if (game_on) {
        runtime_projection_jitter_table = table;
        runtime_projection_jitter_phases = phases;
        runtime_projection_jitter_frame = (const volatile uint32_t *)frame;
    }
    runtime_projection_jitter_slot = slot;
    printf("Projection jitter: the game's projection takes the upscaler jitter (%s, camera update join at %#llx, "
           "stub at %p; BB_PROJECTION_JITTER=0 turns it off); each frame's jitter %s\n", g->name,
           (unsigned long long)g->join, (void *)page,
           game_on ? "follows the game's frame number (its draw script's frame check)"
                   : frame ? "is one value per shown frame (BB_PROJECTION_JITTER_GAME=0)"
                           : "is one value per shown frame (the game's frame check was not found)");
#else
    (void)code;
    (void)size;
#endif
}
