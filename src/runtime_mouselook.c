/* Mouse look (see runtime_mouselook.h).
 *
 * Ported from BilalReloaded's Uncharted port, gow3_pc/src/runtime_mouselook.c and gpu/shim/gow3_mouse.cpp
 * (commit 06b77753, 2026-11-09; Copyright BilalReloaded and contributors, GPL-2.0-or-later, as this
 * project). The handlers, the turn math, the steering patches, the blend sharing, the "turn put back"
 * check, the aim and cover handlers and the U1 aim bookkeeping are his; this file adapts them to this
 * loader's callbacks (probe.c callback_thunk: rdi, rsi, the saved rdx/rcx in regs, the third argument
 * replaced by writing the saved rdx), adds the 1.00 game code (EU CUSA02343 1.00 and US CUSA02320 1.00:
 * every address located here, see the tables at the end) and reads every global from a checked
 * instruction of the game's code instead of a fixed address. Comments marked "(Bilal)" keep his notes.
 *
 * The handlers run on the game's thread inside its camera update, once per camera per frame, so they
 * take the mouse movement since the last update and apply it to the camera state the function is about
 * to use. Small stacks: the game runs this in job fibers with 64 KiB stacks. */
#define _GNU_SOURCE
#include "runtime_mouselook.h"
#include "gpu/bbgpu.h"
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

#define MS_ABI __attribute__((ms_abi))

static unsigned char *image;
static uint64_t image_size;

/* ---- switches ------------------------------------------------------------------------------- */
static int knob(const char *name, int fallback) {
    const char *env=getenv(name);
    return env && env[0] ? env[0]!='0' : fallback;
}
int runtime_mouselook_enabled(void) {
    static int on=-1;
    if (on<0) on=knob("BB_MOUSELOOK",1);
    return on;
}
#define KNOB(fn,env,def) static int fn(void) { static int v=-1; if (v<0) v=runtime_mouselook_enabled() && knob(env,def); return v; }
KNOB(share_enabled,"BB_MOUSELOOK_SHARE",1)   /* every camera of a blend gets the frame's turn */
KNOB(steer_enabled,"BB_MOUSELOOK_STEER",1)   /* the wall rules see mouse turns as steering */
KNOB(u1_enabled,"BB_MOUSELOOK_U1",1)
KNOB(u1_step_enabled,"BB_MOUSELOOK_U1_STEP",0) /* (Bilal) opt-in: the turn applied at the stick step */
KNOB(u1_cover_on,"BB_MOUSELOOK_U1_COVER",1)
KNOB(u1_rail_on,"BB_MOUSELOOK_U1_RAIL",1)
KNOB(u1_aim_on,"BB_MOUSELOOK_U1_AIM",1)
KNOB(u2_aim_on,"BB_MOUSELOOK_U2_AIM",1)
KNOB(u3_aim_on,"BB_MOUSELOOK_U3_AIM",1)
KNOB(u2_cover_on,"BB_MOUSELOOK_U2_COVER",1)
KNOB(u3_cover_on,"BB_MOUSELOOK_U3_COVER",1)
KNOB(frame_clock_on,"BB_MOUSELOOK_FRAME_CLOCK",1) /* FrameTurn tells frames apart by the game's clock too (frame_take); 0: by cameras only */
static float u3_turret_lead(void);
static int aim_frame_on(void), aim_release_on(void), u3_turret_on(void), u3_hang_on(void), u3_hold_fix(void), u3_hold_ms(void), u3_hang_check(int v);   /* (Uncharted 3, below) */
static int u3_hold_foot(void);
static void u3_hold_mount_update(const unsigned char *camera);
static int u1_aim_rebuild_on(void), u1_aim_share_enabled(void), u1_zoom_mode(void);   /* (Uncharted 1, below) */
static int u3_hang_ok[2];
static int u1_cover_enabled(void) { return u1_enabled() && u1_cover_on(); }
static int u1_rail_enabled(void) { return u1_enabled() && u1_rail_on(); }
static int u1_steer_enabled(void) { return u1_enabled() && steer_enabled(); }
static int look_debug(void) {
    static int v=-1;
    if (v<0) { const char *e=getenv("BB_MOUSE_DEBUG"); v=e && e[0]=='1'; }
    return v;
}

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC,&ts);
    return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}
static uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC,&ts);
    return (uint64_t)ts.tv_sec*1000000+(uint64_t)ts.tv_nsec/1000;
}

/* ---- the mouse ------------------------------------------------------------------------------ */
/* (Bilal, gow3_mouse.cpp) The hooks take all counts since the last take; the pad read pauses them while
 * it gives the mouse to the right stick (no camera hook at every recent read), so nothing turns twice. */
static pthread_mutex_t take_lock=PTHREAD_MUTEX_INITIALIZER;
static volatile unsigned look_calls;
static volatile int look_paused;
unsigned runtime_mouselook_calls(void) { return __atomic_load_n(&look_calls,__ATOMIC_RELAXED); }
void runtime_mouselook_pause(int paused) { __atomic_store_n(&look_paused,paused!=0,__ATOMIC_RELAXED); }
/* The counts since the last take (scripted runs: the scripted rate over the time since the last take, an
 * even 1000 Hz mouse); 0 when no mouse reaches the game (not captured, the settings menu open, paused). */
static volatile uint64_t mouse_moved_us;   /* the last take that had counts (the mouse is in use) */
static int take_raw(float *dx, float *dy) {
    *dx=*dy=0.0f;
    if (!runtime_mouselook_enabled()) return 0;
    __atomic_add_fetch(&look_calls,1u,__ATOMIC_RELAXED);
    float rx=0.0f, ry=0.0f;
    const int scripted=runtime_pad_scripted_mouse(&rx,&ry);
    pthread_mutex_lock(&take_lock);
    static uint64_t scripted_last;
    float mx=0.0f, my=0.0f;
    int captured;
    if (scripted) {
        const uint64_t t=now_us();
        float dt=scripted_last ? (float)(t-scripted_last)*1e-6f : 0.0f;
        if (dt>0.25f) dt=0.0f;
        scripted_last=t;
        mx=rx*dt; my=ry*dt;
        captured=1;
    } else {
        captured=bbgpu_mouse_take_look(&mx,&my);
    }
    pthread_mutex_unlock(&take_lock);
    if (!captured || look_paused || bbgpu_overlay_captures_input()) return 0;
    *dx=mx; *dy=my;
    if (mx!=0.0f || my!=0.0f) mouse_moved_us=now_us();
    return 1;
}
static float settings_sensitivity, settings_aim, settings_vertical;
static int settings_invert_y;
static void read_settings(void) {
    runtime_pad_mouse_settings(&settings_sensitivity,&settings_aim,&settings_vertical,&settings_invert_y);
}
/* ---- who has the mouse while an aim button is held ------------------------------------------------------------
 * (Bilal) L2 held: the aim cameras take the mouse and the follow / cover cameras keep still. But at an L2 press the aim
 * camera only starts some frames later (U1: 76-160 ms, measured 2026-11-14), and in a roll with L2 held it is gone for a
 * moment: no camera took the mouse then, so the pad made it the right stick (the "dead spot" at the start of an aim) and
 * the first counts went through the stick's curve or were lost. BB_MOUSELOOK_AIM_START=1 (OFF by default: in U1 the turns made
 * during the zoom blend-in only show at its end, all in one frame, 16-48 degrees measured 2026-11-22; .66 drops them and has
 * no jump, which the user prefers): L2 held counts as an
 * aim for the cameras only once an aim camera hook has run since the press (or within the last 150 ms); until then the
 * follow / cover cameras keep the mouse (U1: see u1_aim_pending). 0: the old rule (L2 alone).
 * L1 (grenade aim): BB_MOUSELOOK_L1_AIM=1 (default): L1 held while an aim camera hook runs counts as an aim too (the
 * aim cameras take the mouse with the aim sensitivity; before: L1 was no aim, the aim hooks gave up and the mouse was
 * the stick). 0: L2 only. */
KNOB(aim_start_fix,"BB_MOUSELOOK_AIM_START",1)
KNOB(l1_aim_fix,"BB_MOUSELOOK_L1_AIM",1)
static volatile uint64_t aim_hook_us;    /* the last call of an aim camera hook (any game) */
static volatile uint64_t aim_press_us;   /* when the aim button(s) went down (aim_buttons_track), 0: up */
static volatile uint64_t aim_release_us; /* when they last went up (aim_buttons_track; the release share, aim_input) */
/* An aim button is held: L2, or L1 (with BB_MOUSELOOK_L1_AIM) while an aim camera runs. */
static int aim_buttons(void) {
    if (runtime_pad_aim_held()) return 1;
    if (!l1_aim_fix() || !runtime_pad_l1_held()) return 0;
    const uint64_t a=aim_hook_us;
    return a && (int64_t)(now_us()-a)<100000;
}
static void aim_buttons_track(void) {
    const int held=runtime_pad_aim_held() || (l1_aim_fix() && runtime_pad_l1_held());
    if (!held) { if (aim_press_us) aim_release_us=now_us(); aim_press_us=0; }
    else if (!aim_press_us) aim_press_us=now_us();
}
/* An aim camera hook runs now (call at its entry). */
static void aim_hook_seen(void) { aim_buttons_track(); aim_hook_us=now_us(); }
/* The aim cameras have the mouse: an aim button is held and (BB_MOUSELOOK_AIM_START) an aim camera has run since the
 * press or within the last 150 ms. */
static int aiming(void) {
    aim_buttons_track();
    if (!aim_buttons()) return 0;
    if (!aim_start_fix()) return 1;
    const uint64_t a=aim_hook_us, p=aim_press_us;
    return a && (a>=p || (int64_t)(now_us()-a)<150000);
}
/* Radians per mouse count at sensitivity 1: (Bilal) 0.0011 rad, about 0.063 degrees, a 2,000-count swipe
 * turns about 126 degrees. The launcher's sensitivity scales it (1.00 = his default); while aiming the
 * aiming sensitivity goes on top. BB_MOUSELOOK_DEGREES=<degrees per count at 1.0> for tests. */
static float look_scale(void) {
    static float base=-1.0f;
    if (base<0.0f) {
        const char *e=getenv("BB_MOUSELOOK_DEGREES");
        const float d=e && *e ? (float)atof(e) : 0.0f;
        base=d>0.0f ? d*0.017453292f : 0.0011f;
    }
    read_settings();
    const float s=settings_sensitivity>0.0f ? settings_sensitivity : 1.0f;
    const float aim=aiming() && settings_aim>0.0f ? settings_aim : 1.0f;
    return base*s*aim;
}
static float look_invert(void) { return settings_invert_y ? -1.0f : 1.0f; }
float runtime_mouse_camera_vertical(void);   /* runtime_pad.c: "Camera up and down", the cameras that move along the game's arc */
/* The movement with the up/down speed applied. */
static int take_mouse_now(float *dx, float *dy) {
    if (!take_raw(dx,dy)) return 0;
    read_settings();
    *dy*=settings_vertical>0.0f ? settings_vertical : 1.0f;
    return 1;
}
/* ---- Uncharted 1: the follow camera's mouse spring (tuned lag) ------------------------------------------------
 * U1's follow camera shows a mouse turn through its position spring (u1_spring_yaw): ~100 ms to half a yaw step and
 * ~200 ms for pitch, against 67-83 ms in U2 and 88-118 ms in U3 (their own springs, measured 2026-11-14). Turning the
 * spring with the mouse (u1_spring_yaw / u1_spring_arc) shows a turn in the frame it is made (~20 ms, the pipeline),
 * which felt too sharp. So the follow camera's mouse movement goes through a spring of its own first: critically
 * damped (the games' SmoothCD kind), the same for yaw and pitch, half of a step shown after BB_MOUSELOOK_U1_LAG_MS
 * (default 55: with the pipeline ~75 ms, U2's), and what it gives each frame turns the direction and the game's spring
 * state together. Counts are kept exactly: what the spring still owes is paid out to the follow camera (or at once to
 * any other camera hook that takes the mouse: aim, cover, the jeep gun); only after 0.5 s with no follow camera (a
 * cutscene, a load) is it dropped, as the movement itself would be.
 * BB_MOUSELOOK_U1_LAG_FIX=0: the shipped behaviour (the turn through the game's own spring, ~100 / ~200 ms);
 * BB_MOUSELOOK_U1_LAG_MS=0: the turn shown at once (the 2026-11-14 fix). */
KNOB(u1_lag_fix,"BB_MOUSELOOK_U1_LAG_FIX",1)
static float u1_lag_half_ms(void) {
    static float ms=-1.0f;
    if (ms<0.0f) {
        const char *e=getenv("BB_MOUSELOOK_U1_LAG_MS");
        ms=e && *e ? (float)atof(e) : 55.0f;
        if (!(ms>=0.0f)) ms=55.0f;
        if (ms>300.0f) ms=300.0f;
    }
    return ms;
}
static struct {
    pthread_mutex_t lock;
    float owed[2], rate[2];   /* counts still to show, and the spring's rate (counts/s) */
    uint64_t last_us;         /* the last follow camera take */
} u1_lag={.lock=PTHREAD_MUTEX_INITIALIZER};
/* What the follow camera's spring still owes, added to dx, dy (and cleared). */
static void u1_lag_flush(float *dx, float *dy) {
    pthread_mutex_lock(&u1_lag.lock);
    *dx+=u1_lag.owed[0]; *dy+=u1_lag.owed[1];
    u1_lag.owed[0]=u1_lag.owed[1]=u1_lag.rate[0]=u1_lag.rate[1]=0.0f;
    pthread_mutex_unlock(&u1_lag.lock);
}
/* The movement for U1's follow camera (as take_mouse) through the spring: 1 when there is something to turn. */
static int u1_lag_take(float *dx, float *dy) {
    const int took=take_mouse_now(dx,dy);
    if (!took) *dx=*dy=0.0f;
    const uint64_t now=now_us();
    pthread_mutex_lock(&u1_lag.lock);
    if (u1_lag.last_us && now-u1_lag.last_us>500000) u1_lag.owed[0]=u1_lag.owed[1]=u1_lag.rate[0]=u1_lag.rate[1]=0.0f;
    float dt=u1_lag.last_us ? (float)(now-u1_lag.last_us)*1e-6f : 0.0f;
    if (dt>0.1f) dt=0.1f;
    u1_lag.last_us=now;
    const float half=u1_lag_half_ms();
    const float in[2]={*dx,*dy};
    float out[2];
    for (int i=0;i<2;++i) {
        float o=u1_lag.owed[i]+in[i];
        if (half<=0.0f) { out[i]=o; u1_lag.owed[i]=u1_lag.rate[i]=0.0f; continue; }
        /* critically damped toward the total: error e = shown - total, e(t) = (e0 + (v0 + w e0) t) exp(-w t) */
        const float w=1.678f/(half*0.001f);   /* (1 - (1 + w t) exp(-w t) = 0.5 at w t = 1.678) */
        const float e0=-o, v0=u1_lag.rate[i], ex=expf(-w*dt), k=v0+w*e0;
        const float e1=(e0+k*dt)*ex, v1=(v0-w*k*dt)*ex;
        out[i]=e1-e0;
        o=-e1;
        /* the last bit at once (exact totals, nothing left to creep) */
        if (fabsf(o)<0.02f && fabsf(v1)*0.01f<0.02f) { out[i]+=o; o=0.0f; u1_lag.rate[i]=0.0f; }
        else u1_lag.rate[i]=v1;
        if (!isfinite(out[i]) || !isfinite(o)) { out[i]=u1_lag.owed[i]+in[i]; o=0.0f; u1_lag.rate[i]=0.0f; }
        u1_lag.owed[i]=o;
    }
    pthread_mutex_unlock(&u1_lag.lock);
    *dx=out[0]; *dy=out[1];
    return took || out[0]!=0.0f || out[1]!=0.0f;
}
/* The movement with the up/down speed applied (anything U1's follow camera spring still owes added). */
static int take_mouse(float *dx, float *dy) {
    const int took=take_mouse_now(dx,dy);
    if (!took) *dx=*dy=0.0f;
    float ox=0.0f, oy=0.0f;
    u1_lag_flush(&ox,&oy);
    *dx+=ox; *dy+=oy;
    return took || ox!=0.0f || oy!=0.0f;
}
/* (Bilal) While aiming the aim cameras take the mouse (their own hooks below); the follow camera keeps
 * still (a turn of it would only show after aiming). It neither takes the movement nor counts as a hook
 * call then, so the pad's direct mode while aiming means an aim hook took the mouse at every pad read. */
static volatile uint64_t look_camera_ms;   /* the last call of a follow / cover camera hook (take_look) */
static int take_look(float *dx, float *dy) {
    look_camera_ms=now_ms();
    if (aiming()) { *dx=*dy=0.0f; return 0; }
    return take_mouse(dx,dy);
}
static int u1_lag_on(void);
/* U1's follow camera: as take_look, through its mouse spring (u1_lag_take). */
static int take_look_u1_follow(float *dx, float *dy) {
    if (!u1_lag_on()) return take_look(dx,dy);
    look_camera_ms=now_ms();
    if (aiming()) { *dx=*dy=0.0f; return 0; }
    return u1_lag_take(dx,dy);
}
/* (Bilal) The games' own invert options flip the stick when the camera reads it; the mouse-as-stick path
 * (climbing, ...) goes through them, so the direct turns do as well. */
static void game_invert(const int *flags, float *dx, float *dy) {
    if (!flags) return;
    if (flags[0]) *dx=-*dx;
    if (flags[1]) *dy=-*dy;
}

/* ---- trace and debug (test aids) ------------------------------------------------------------ */
/* BB_MOUSE_TRACE=<file> (Bilal's GOW3_MOUSE_TRACE): one line per camera hook call and per pad read.
 * Hooks: "<s> <hook> <camera> <newest> <heading> <pitch> <dx> <dy> <mode> <extra> <extra> <vtable>",
 * heading in degrees about +Y at the call's entry (before the turn), dx/dy the counts it turned by,
 * mode d (direct turn), s (shared: another camera's turn of this frame), - (nothing to turn), p (the pad
 * gave the mouse to the stick), f (fallback: the camera put turns back), u (unusable direction), r
 * (aim released), o (off). Pad reads: "<s> pad <direct> <stick x> <stick y>". */
static FILE *trace_file;
static pthread_mutex_t trace_lock=PTHREAD_MUTEX_INITIALIZER;
static void trace_init(void) {
    const char *path=getenv("BB_MOUSE_TRACE");
    trace_file=path && path[0] ? fopen(path,"w") : NULL;
    if (trace_file) setvbuf(trace_file,NULL,_IOFBF,1<<16);
}
static double trace_seconds(void) { return (double)now_us()*1e-6; }
static float dir_heading(const float *dir) { return dir ? atan2f(dir[0],dir[2])*57.29578f : 0.0f; }
static float dir_pitch(const float *dir) { return dir ? atan2f(dir[1],sqrtf(dir[0]*dir[0]+dir[2]*dir[2]))*57.29578f : 0.0f; }
static _Thread_local float trace_extra[2];
/* The newest follow camera's heading (degrees) and a count of its updates: the benchmark steers its turn by it
 * (gpu/shim/bbport_benchmark.cpp). The follow cameras' hooks only (u1f, u2f, u3f), not the aim and cover cameras'. */
static volatile float follow_heading;
static volatile unsigned follow_heading_count;
unsigned runtime_mouselook_heading(float *degrees) {
    const unsigned count=__atomic_load_n(&follow_heading_count,__ATOMIC_ACQUIRE);
    *degrees=follow_heading;
    return count;
}
static void mouse_trace(const char *hook, const void *camera, int newest, float heading, float pitch, float dx, float dy,
                        char mode) {
    if (newest && hook[0]=='u' && hook[2]=='f' && !hook[3] && isfinite(heading)) {
        follow_heading=heading;
        __atomic_add_fetch(&follow_heading_count,1,__ATOMIC_RELEASE);
    }
    if (!trace_file) return;
    uintptr_t vtable=camera ? *(const uintptr_t *)camera : 0;
    vtable=vtable>(uintptr_t)image && vtable<(uintptr_t)image+image_size ? vtable-(uintptr_t)image : 0;
    pthread_mutex_lock(&trace_lock);
    fprintf(trace_file,"%.4f %s %p %d %.3f %.3f %.1f %.1f %c %.3f %.3f %#llx\n",trace_seconds(),hook,camera,newest,
            heading,pitch,dx,dy,mode,trace_extra[0],trace_extra[1],(unsigned long long)vtable);
    static unsigned lines;
    if (++lines%32==0) fflush(trace_file);
    pthread_mutex_unlock(&trace_lock);
    trace_extra[0]=trace_extra[1]=0.0f;
}
/* "<s> <hook>v <camera> dir <x y z> up <x y z>": an aim direction at the hook's entry and the up axis the game turns it
 * about (aim_frame; the rotation axis of the stick's turns shows from two lines in a row). */
static void trace_vectors(const char *hook, const void *camera, const float *dir, const float *up) {
    if (!trace_file || !dir) return;
    pthread_mutex_lock(&trace_lock);
    fprintf(trace_file,"%.4f %sv %p dir %.5f %.5f %.5f up %.5f %.5f %.5f\n",trace_seconds(),hook,camera,dir[0],dir[1],dir[2],
            up ? up[0] : 0.0f,up ? up[1] : 1.0f,up ? up[2] : 0.0f);
    pthread_mutex_unlock(&trace_lock);
}
void runtime_mouselook_trace_pad(int direct, float stick_x, float stick_y) {
    if (!trace_file) return;
    pthread_mutex_lock(&trace_lock);
    fprintf(trace_file,"%.4f pad %d %.3f %.3f\n",trace_seconds(),direct,stick_x,stick_y);
    pthread_mutex_unlock(&trace_lock);
}
/* BB_MOUSE_DEBUG=1: once a second per game the camera's heading, how far it turned and the stick it read. */
static void stick_debug(const char *game, const float *look, const float *stick) {
    static uint64_t last;
    static float last_heading;
    static unsigned calls;
    ++calls;
    const uint64_t now=now_ms();
    if (now-last<1000 || !look || !stick) return;
    const float heading=atan2f(look[0],look[2])*57.29578f;
    float turned=heading-last_heading;
    while (turned>180.0f) turned-=360.0f;
    while (turned<-180.0f) turned+=360.0f;
    printf("Mouse look debug: %s heading %.1f, turned %.1f over %u calls, right stick %.2f %.2f\n",game,heading,
           last ? turned : 0.0f,calls,stick[2],stick[3]);
    fflush(stdout);
    last=now;
    last_heading=heading;
    calls=0;
}

/* ---- game code: the sites and globals of each version ----------------------------------------- */
/* A global the handlers read, found from an instruction of the game's code that loads its address
 * ("lea reg, [rip + disp32]", 7 bytes: the 3 opcode bytes are checked, then the address resolved). */
typedef struct { uint64_t at; unsigned char op[3]; } CodeRef;
static unsigned char *code_ref(const CodeRef *r) {
    if (!r->at || r->at+7>image_size || memcmp(image+r->at,r->op,3)) return NULL;
    int32_t disp;
    memcpy(&disp,image+r->at+3,4);
    const int64_t target=(int64_t)r->at+7+disp;
    return target>0 && (uint64_t)target<image_size ? image+target : NULL;
}
typedef struct {
    const char *version;
    uint64_t follow, step, arc, cover, aim, rail;          /* hook sites (and the arc step called) */
    CodeRef invert, frame_time, clock;                    /* invert base (+0x4818 ..), float, int* */
    uint64_t read_x, read_x_calls[2], after_step;         /* steering patch sites */
    unsigned char read_x_code[19];
    uint64_t curve, height;   /* the follow camera's arc curve (vtable + 0x130) and look-at height (+ 0x128) */
} U1Code;
typedef struct {
    const char *version;
    uint64_t input, pitch, aim, cover;
    CodeRef clock, invert, aim_lo, aim_hi;   /* clock struct (+0x184 clock, +0x18c frame time), invert base (+0x485c ..) */
    uint64_t store;                          /* mov [reg + 0x271], al after the input */
    unsigned char store_code[8];
    unsigned store_len;
    uint64_t curve;                          /* the follow camera's vertical curve (vtable + 0x1c8) */
} U2Code;
typedef struct {
    const char *version;
    uint64_t input, pitch, aim, cover;
    CodeRef clock, options, aim_invert, aim_limits; /* clock.at 0: the clock struct is the input's 7th argument */
    uint64_t store;                                 /* mov [rbx + 0x2c1], al after the input */
    uint64_t target;                                /* the follow camera's target position (vtable + 0x2a8) */
} U3Code;
/* Uncharted 1: the same code in both versions, moved (only the rip-relative operands differ). */
static const U1Code u1_codes[]={
    {"1.02",0xaff80,0xaac90,0xaa7b0,0xa4670,0x276a10,0x2a9690,
     {0xb1b60,{0x48,0x8d,0x05}},{0xb0182,{0x4c,0x8d,0x35}},{0xb022e,{0x48,0x8d,0x05}},
     0xb1b60,{0xb0219,0xb08e5},0xb0204,
     {0x48,0x8d,0x05,0xa1,0x66,0x8a,0x00,0x83,0xb8,0x18,0x48,0x00,0x00,0x00,0xc5,0xfa,0x10,0x47,0x08},0xaa500,0xaa0e0},
    {"1.00",0xafe90,0xaaba0,0xaa6c0,0xa4590,0x2764c0,0x2a90a0,
     {0xb1a70,{0x48,0x8d,0x05}},{0xb0092,{0x4c,0x8d,0x35}},{0xb013e,{0x48,0x8d,0x05}},
     0xb1a70,{0xb0129,0xb07f5},0xb0114,
     {0x48,0x8d,0x05,0x11,0x27,0x8e,0x00,0x83,0xb8,0x18,0x48,0x00,0x00,0x00,0xc5,0xfa,0x10,0x47,0x08},0xaa410,0xa9ff0},
};
/* Uncharted 2 and 3 1.00 are compiled differently from 1.02: located by the camera fields each function
 * uses, its calls and its callers (the struct offsets are the same in both versions). */
static const U2Code u2_codes[]={
    {"1.02",0x428f40,0x4288d0,0x450e40,0x417450,
     {0x4290b6,{0x4c,0x8d,0x2d}},{0x71a867,{0x48,0x8d,0x05}},{0x71b39e,{0x48,0x8d,0x05}},{0x71b3b5,{0x48,0x8d,0x05}},
     0x430a96,{0x88,0x83,0x71,0x02,0x00,0x00},6,0x428750},
    {"1.00",0x16d920,0x16d280,0x18c9a0,0x161070,
     {0x16d9de,{0x48,0x8d,0x15}},{0x3355d4,{0x48,0x8d,0x05}},{0x334ce9,{0x48,0x8d,0x05}},{0x334d00,{0x48,0x8d,0x05}},
     0x175915,{0x41,0x88,0x84,0x24,0x71,0x02,0x00,0x00},8,0x16cfd0},
};
static const U3Code u3_codes[]={
    {"1.02",0x4e42f0,0x100ef90,0x511370,0x4cd030,
     {0x4e446a,{0x48,0x8d,0x1d}},{0x4e43f1,{0x48,0x8d,0x0d}},{0x929324,{0x48,0x8d,0x0d}},{0x929951,{0x48,0x8d,0x0d}},
     0x4ec5c3,0x4e4020},
    {"1.00",0x11d4e0,0x6a5600,0x13c230,0x10e6d0,
     {0,{0,0,0}},{0x6a99a2,{0x48,0x8d,0x0d}},{0x3194fd,{0x48,0x8d,0x0d}},{0x317bf5,{0x48,0x8d,0x0d}},
     0x125a73,0x11d2f0},
};
/* The original bytes at each hook site (24: whole instructions, the first 6 moved to the thunk). */
#define PROLOGUE 0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56
#define PUSHES5 PROLOGUE,0x41,0x55,0x41,0x54,0x53
static const unsigned char sig_u1_follow[]={PUSHES5,0x48,0x81,0xec,0x78,0x02,0x00,0x00,0x48,0x89,0xd3,0x49};
static const unsigned char sig_u1_step[]={PUSHES5,0x48,0x81,0xec,0xa8,0x00,0x00,0x00,0xc5,0xfa,0x11,0x85};
static const unsigned char sig_u1_arc[]={PUSHES5,0x48,0x81,0xec,0x88,0x00,0x00,0x00,0xc5,0xfa,0x11,0x45};
static const unsigned char sig_u1_cover[]={PUSHES5,0x48,0x81,0xec,0x88,0x01,0x00,0x00,0x49,0x89,0xd7,0x48};
static const unsigned char sig_u1_aim[]={PUSHES5,0x48,0x81,0xec,0x08,0x03,0x00,0x00,0x45,0x89,0xc4,0x48};
static const unsigned char sig_u1_rail[]={PUSHES5,0x50,0x49,0x89,0xd7,0x49,0x89,0xf4,0x49,0x89,0xfe,0x45};
static const unsigned char sig_u2_input_102[]={PUSHES5,0x48,0x83,0xec,0x78,0xc5,0xfa,0x11,0x85,0x70,0xff,0xff};
static const unsigned char sig_u2_input_100[]={PUSHES5,0x48,0x83,0xec,0x68,0xc5,0xfa,0x11,0x45,0x8c,0x4c,0x89};
static const unsigned char sig_u2_pitch[]={PUSHES5,0x48,0x81,0xec,0x88,0x00,0x00,0x00,0xc5,0xfa,0x11,0x45};
static const unsigned char sig_u2_aim_102[]={PUSHES5,0x48,0x81,0xec,0xd8,0x01,0x00,0x00,0x49,0x89,0xf6,0x49};
static const unsigned char sig_u2_aim_100[]={PUSHES5,0x48,0x81,0xec,0x38,0x01,0x00,0x00,0x49,0x89,0xf6,0x49};
static const unsigned char sig_u2_cover_102[]={PUSHES5,0x48,0x81,0xec,0x68,0x01,0x00,0x00,0x49,0x89,0xd7,0x48};
static const unsigned char sig_u2_cover_100[]={PUSHES5,0x48,0x81,0xec,0xa8,0x01,0x00,0x00,0x49,0x89,0xd7,0x49};
static const unsigned char sig_u3_input_102[]={PUSHES5,0x48,0x81,0xec,0xc8,0x00,0x00,0x00,0x45,0x89,0xc7,0x48};
static const unsigned char sig_u3_input_100[]={PUSHES5,0x48,0x81,0xec,0xc8,0x00,0x00,0x00,0xc5,0xfa,0x11,0x85};
static const unsigned char sig_u3_pitch_102[]={0x55,0x48,0x89,0xe5,0x41,0x56,0x53,0x48,0x81,0xec,0xa0,0x00,0x00,0x00,
                                               0xc5,0xf8,0x28,0xd1,0x48,0x89,0xfb,0x4c,0x8d,0x35};
static const unsigned char sig_u3_pitch_100[]={PROLOGUE,0x41,0x54,0x53,0x48,0x83,0xec,0x30,0xc5,0xf8,0x28,0xd1,0x49,0x89,
                                               0xfc,0x4c,0x8d};
static const unsigned char sig_u3_aim_102[]={PUSHES5,0x48,0x81,0xec,0xb8,0x06,0x00,0x00,0x48,0x89,0xf3,0x49};
static const unsigned char sig_u3_aim_100[]={PUSHES5,0x48,0x81,0xec,0x98,0x01,0x00,0x00,0x49,0x89,0xf6,0x48};
static const unsigned char sig_u3_cover_102[]={PUSHES5,0x48,0x81,0xec,0xf8,0x00,0x00,0x00,0x49,0x89,0xf6,0x49};
static const unsigned char sig_u3_cover_100[]={PROLOGUE,0x41,0x54,0x53,0x48,0x81,0xec,0x90,0x00,0x00,0x00,0x49,0x89,
                                               0xf6,0x49,0x89,0xff};
static int code_is(uint64_t at, const unsigned char *bytes, size_t n) {
    return at && at+n<=image_size && !memcmp(image+at,bytes,n);
}

/* The version this game runs (NULL: none matched, the mouse stays the right stick) and its globals. */
static const U1Code *u1;
static const U2Code *u2;
static const U3Code *u3;
static struct {
    const int *invert;        /* follow camera: left/right, up/down */
    const int *rail_invert;   /* the jeep's gun */
    const float *frame_time;
    const int *const *clock;  /* -> ints, [2] the frame counter */
} u1g;
static struct {
    const unsigned char *clock_base; /* +0x184 the clock (300 per second), +0x18c the frame time */
    const int *invert, *aim_invert;
    const float *aim_lo, *aim_hi;    /* degrees: down, up */
} u2g;
static struct {
    const unsigned char *clock_base; /* +0x194 the clock, +0x19c the frame time; NULL: the input's 7th argument */
    const unsigned char *const *options;
    const unsigned char *aim_invert, *aim_limits;
} u3g;

void runtime_mouselook_prepare(unsigned char *base, uint64_t size) {
    image=base;
    image_size=size;
    trace_init();
    if (!runtime_mouselook_enabled()) { puts("Mouse look: off (BB_MOUSELOOK=0): the mouse is the right stick"); return; }
    for (size_t i=0;i<sizeof(u1_codes)/sizeof(*u1_codes) && !u1;++i) {
        const U1Code *c=&u1_codes[i];
        if (!code_is(c->follow,sig_u1_follow,24) || !code_is(c->arc,sig_u1_arc,24)) continue;
        const unsigned char *inv=code_ref(&c->invert), *ft=code_ref(&c->frame_time), *clk=code_ref(&c->clock);
        if (!inv || !ft || !clk) { printf("Mouse look: Uncharted 1 %s: a global was not found: the mouse is the right stick\n",c->version); break; }
        u1g.invert=(const int *)(inv+0x4818);
        u1g.rail_invert=(const int *)(inv+0x4820);
        u1g.frame_time=(const float *)ft;
        u1g.clock=(const int *const *)clk;
        u1=c;
        printf("Mouse look: Uncharted 1 (game code %s): follow, cover, aim and jeep gun cameras\n",c->version);
        if (u1_lag_on()) printf("Mouse look: Uncharted 1 follow camera lag tuned: the mouse's own spring, half a turn in %.0f ms "
                                "(BB_MOUSELOOK_U1_LAG_FIX=0: the game's spring, ~100 / 200 ms)\n",u1_lag_half_ms());
        else puts("Mouse look: Uncharted 1 follow camera: the game's own spring (BB_MOUSELOOK_U1_LAG_FIX=0)");
        if (u1_zoom_mode()) printf("Mouse look: Uncharted 1 zoom camera blend-in: %s while the mouse is in use (BB_MOUSELOOK_U1_ZOOM=%d)\n",
                                   u1_zoom_mode()==1 ? "the update sees weight 1" : "the aim vector is not rebuilt",u1_zoom_mode());
        printf("Mouse look: Uncharted 1 aim start: %s; put-back aim turns given again: %s; follow camera shares the aim's turn: %s\n",
               aim_start_fix() ? "the follow camera keeps the mouse until the aim camera runs" : "L2 alone (BB_MOUSELOOK_AIM_START=0)",
               u1_aim_rebuild_on() ? "on" : "off", u1_aim_share_enabled() ? "on" : "off");
    }
    for (size_t i=0;i<sizeof(u2_codes)/sizeof(*u2_codes) && !u2;++i) {
        const U2Code *c=&u2_codes[i];
        const int v102=i==0;
        if (!code_is(c->input,v102 ? sig_u2_input_102 : sig_u2_input_100,24) || !code_is(c->pitch,sig_u2_pitch,24)) continue;
        const unsigned char *clk=code_ref(&c->clock), *inv=code_ref(&c->invert), *lo=code_ref(&c->aim_lo), *hi=code_ref(&c->aim_hi);
        if (!clk || !inv || !lo || !hi) { printf("Mouse look: Uncharted 2 %s: a global was not found: the mouse is the right stick\n",c->version); break; }
        u2g.clock_base=clk;
        u2g.invert=(const int *)(inv+0x485c);
        u2g.aim_invert=(const int *)(inv+0x4864);
        u2g.aim_lo=(const float *)lo;
        u2g.aim_hi=(const float *)hi;
        u2=c;
        printf("Mouse look: Uncharted 2 (game code %s): follow, cover and aim cameras\n",c->version);
        if (aim_frame_on()) puts("Mouse look: Uncharted 2 aim camera turns about the axis the game gives its aim function (+0x1f40; BB_MOUSELOOK_AIM_FRAME=0: about the vertical)");
        if (aim_release_on()) puts("Mouse look: Uncharted 2 aim release: the fading aim camera shares the follow cameras' turn for 1.2 s (BB_MOUSELOOK_AIM_RELEASE=0: it keeps still)");
    }
    for (size_t i=0;i<sizeof(u3_codes)/sizeof(*u3_codes) && !u3;++i) {
        const U3Code *c=&u3_codes[i];
        const int v102=i==0;
        if (!code_is(c->input,v102 ? sig_u3_input_102 : sig_u3_input_100,24) ||
            !code_is(c->pitch,v102 ? sig_u3_pitch_102 : sig_u3_pitch_100,24)) continue;
        const unsigned char *clk=c->clock.at ? code_ref(&c->clock) : NULL;
        const unsigned char *opt=code_ref(&c->options), *ainv=code_ref(&c->aim_invert), *lim=code_ref(&c->aim_limits);
        if ((c->clock.at && !clk) || !opt || !ainv || !lim) {
            printf("Mouse look: Uncharted 3 %s: a global was not found: the mouse is the right stick\n",c->version);
            break;
        }
        u3g.clock_base=clk;
        u3g.options=(const unsigned char *const *)opt;
        u3g.aim_invert=ainv;
        u3g.aim_limits=lim;
        u3=c;
        printf("Mouse look: Uncharted 3 (game code %s): follow, cover and aim cameras\n",c->version);
        u3_hang_ok[i]=u3_hang_check((int)i);
        if (u3_hang_on()) printf("Mouse look: Uncharted 3 hanging aim camera: %s\n",u3_hang_ok[i] ? "the mouse turns it (BB_MOUSELOOK_U3_HANG=0: the stick)" : "other code, the stick there");
        if (u3_turret_on()) printf("Mouse look: Uncharted 3 mounted guns: the aim keeps within %.0f degrees of the gun, the rest given as it turns (BB_MOUSELOOK_U3_TURRET=0: the aim 1:1)\n",u3_turret_lead()*57.29578f);
        if (aim_release_on()) puts("Mouse look: Uncharted 3 aim release: the fading aim camera shares the follow cameras' turn for 1.2 s (BB_MOUSELOOK_AIM_RELEASE=0: it keeps still)");
        if (aim_frame_on()) puts("Mouse look: Uncharted 3 aim cameras turn about the up axis the game gives its aim (it leans with Drake on the tilted hulk of chapter 12; BB_MOUSELOOK_AIM_FRAME=0: about the vertical)");
        if (u3_hold_fix()) printf("Mouse look: Uncharted 3 aim hold: after an aim the camera stays where it was aimed, %s (mouse and pad; a change from the original game, which eases it toward the mount's heading; BB_U3_AIM_HOLD=0: the game's recentre)\n",
                                  u3_hold_ms()>0 ? "for BB_MOUSELOOK_U3_HOLD_MS" : "until the player turns it");
        if (u3_hold_fix()) puts(u3_hold_foot() ? "Mouse look: Uncharted 3 aim hold gate: everywhere, on foot too (BB_U3_AIM_HOLD_FOOT=1)"
                                               : "Mouse look: Uncharted 3 aim hold gate: only while riding (player state RideHorse or Jetski); on foot the game's own recentre (BB_U3_AIM_HOLD_FOOT=1: everywhere)");
    }
    if (!u1 && !u2 && !u3) puts("Mouse look: no known camera code in this executable (the mouse is the right stick)");
    fflush(stdout);
}

/* ---- shared turn math (Bilal) ---------------------------------------------------------------- */
/* Yaw about +Y: the same angle convention as the games' stick path (positive stick X = negative angle =
 * turning right). */
static void rotate_look(float *look, float dx, float per_count) {
    const float angle=-dx*per_count;
    const float c=cosf(angle), s=sinf(angle);
    const float x=look[0], z=look[2];
    look[0]=x*c+z*s;
    look[2]=z*c-x*s;
}
static void rotate_xz(float *v, float angle) {
    const float c=cosf(angle), s=sinf(angle);
    const float x=v[0], z=v[2];
    v[0]=x*c+z*s;
    v[2]=z*c-x*s;
}
static float wrap_angle(float a) {
    while (a>3.14159265f) a-=6.28318531f;
    while (a<-3.14159265f) a+=6.28318531f;
    return a;
}
/* (Bilal) One mouse turn per frame for every camera whose input runs in that frame: while the games blend
 * from one follow camera to another (near walls, narrow spots, a new camera setting with another field of
 * view) the input function runs for each camera of the blend, and the stick turns all of them. A camera
 * seen again starts a new frame; the others of the frame get the same turn. The game's clock tells the frames
 * apart too (frame: its value at this call, -1 unknown): a camera that replaces another (no blend) runs first in
 * the next frame, and it was taken for a second camera of the last frame - it got that frame's turn again (a turn
 * shown twice) and took no mouse, so the pad read saw a read without a hook call and gave the mouse to the stick for
 * 4 reads (measured in U3 ch2: 22 of 900 counts of a sweep turned at the stick's slow curve). */
typedef struct {
    const void *cameras[4];
    unsigned count;
    float dx, dy;
    int took;
    uint64_t at;     /* ms of the frame's take */
    int64_t frame;   /* the game's clock at the frame's take (-1: unknown) */
    uint64_t at_us;  /* us of the frame's take */
    float period;    /* us between takes, smoothed (the frame time) */
} FrameTurn;
static pthread_mutex_t frame_lock=PTHREAD_MUTEX_INITIALIZER;
#ifdef BB_MOUSE_DUMP_BUILD
static volatile int dump_armed; /* BB_MOUSE_DUMP: a mouse turn was taken (camera_dump) */
#endif
static int frame_take(FrameTurn *t, const void *camera, int64_t frame, float *dx, float *dy, char *mode) {
    pthread_mutex_lock(&frame_lock);
    const uint64_t now=now_ms();
    int seen=0;
    for (unsigned i=0;i<t->count;++i) seen|=t->cameras[i]==camera;
    /* Without the game's clock (U3 1.00, U1 without its counter): the cameras of one frame run back to back, so a call
     * half a frame after the take is the next frame. The frame time is learned only from takes that are surely a new
     * frame (a camera seen again, or the clock moved on), never from a split. */
    const uint64_t us=now_us();
    const float since=(float)(us-t->at_us);
    const int clocked=frame>=0 && t->frame>=0;
    const int same_frame=!frame_clock_on() || (clocked ? frame==t->frame : since<0.5f*(t->period>0.0f ? t->period : 8000.0f));
    if (share_enabled() && !seen && same_frame && t->count>0 && t->count<4 && now-t->at<100) {
        t->cameras[t->count++]=camera;
        *dx=t->dx; *dy=t->dy; *mode='s';
        const int took=t->took;
        pthread_mutex_unlock(&frame_lock);
        return took;
    }
    t->took=take_look(dx,dy);
    t->dx=t->took ? *dx : 0.0f;
    t->dy=t->took ? *dy : 0.0f;
    t->cameras[0]=camera;
    t->count=1;
    t->at=now;
    t->frame=frame;
    const int new_frame=seen || (clocked && frame!=t->frame);
    if (new_frame && t->at_us && since>0.0f && since<100000.0f) t->period=t->period>0.0f ? t->period+(since-t->period)*0.1f : since;
    t->at_us=us;
    *mode=!t->took ? 'p' : (*dx!=0.0f || *dy!=0.0f) ? 'd' : '-';
#ifdef BB_MOUSE_DUMP_BUILD
    if (*mode=='d') dump_armed=1;
#endif
    const int took=t->took;
    pthread_mutex_unlock(&frame_lock);
    return took;
}
/* (Bilal, near walls) The follow cameras keep the stick they read and look at it again after turning: the
 * update pulls the camera in front of a wall at once while the stick turns it (|right x| > 0.2), runs a
 * wall timer while it turns hard (|x| >= 0.7 for 0.4 s), and the input function notes the player's
 * steering (a flag, its time: a walking Drake's camera swings behind him only some time after the last
 * steering, the end of a scripted auto turn). The mouse turned the direction with the stick at 0, so near
 * walls the camera acted as if nobody steered it. A mouse turn also puts the stick deflection that turns
 * the camera as fast (the yaw rate over the stick's full rate, smoothed over ~50 ms) into the kept stick
 * for those readers and notes the steering the same way; the input function itself gets a copy of the real
 * stick (it would turn by the deflection otherwise). */
typedef struct {
    float rate;    /* smoothed mouse yaw rate, rad/s */
    float x;       /* the stick deflection that turns as fast, -1..1 */
    uint64_t at;   /* ms of the last update */
} Steer;
static void steer_update(Steer *s, float dx, float per_count, float dt, float full_rate) {
    const uint64_t now=now_ms();
    if (now-s->at>100) s->rate=0.0f;
    s->at=now;
    if (!(dt>1e-4f && dt<0.25f)) dt=1.0f/60.0f;
    const float k=dt/(dt+0.05f);
    s->rate+=(dx*per_count/dt-s->rate)*k;
    float x=full_rate>1e-4f && isfinite(full_rate) ? s->rate/full_rate : 0.0f;
    if (!isfinite(x) || fabsf(x)<0.01f) x=0.0f;
    s->x=x>1.0f ? 1.0f : x<-1.0f ? -1.0f : x;
}
typedef struct {
    unsigned kept;       /* the kept stick (left x, y, right x, y) */
    unsigned steered;    /* byte: 1 = the player steered */
    unsigned steer_time; /* int: the clock when the player last steered */
    unsigned timer;      /* int: the timer the stick X keeps up (within 0.5 s) */
    unsigned auto_turn;  /* byte: a scripted turn toward a direction, ended by steering */
} SteerFields;
static const SteerFields u2_steer_fields={0x344,0x9f30,0x9f00,0x9f08,0x9ed1};
static const SteerFields u3_steer_fields={0x3c4,0x7930,0x7900,0x7908,0x78d0};
static Steer u1_steer, u2_steer, u3_steer;
/* 1 while the mouse turns the camera whose input or stick step ran last: the games' "the player steers"
 * result after it gets this too (runtime_mouselook_install_patches). */
static volatile int mouse_steering;
static int steering_now(const Steer *s) {
    return steer_enabled() && s->x!=0.0f && now_ms()-s->at<100;
}
static _Thread_local float stick_copy[4];
/* The kept stick and the steering notes for one follow camera; returns the stick copy for the input (NULL:
 * nothing written into the kept stick). ticks: the game's clock now. */
static void *steer_camera(const SteerFields *g, const Steer *s, unsigned char *camera, void *stick, int ticks) {
    const float x=s->x;
    if (!steer_enabled() || x==0.0f || !camera) return NULL;
    camera[g->steered]=1;
    *(int *)(camera+g->steer_time)=ticks;
    if (fabsf(x)>0.3f) camera[g->auto_turn]=0;
    int *timer=(int *)(camera+g->timer);
    if ((float)(ticks-*timer)*(1.0f/300.0f)<0.5f) *timer=ticks;
    if ((unsigned char *)stick!=camera+g->kept) return NULL;
    float *kept=(float *)stick;
    memcpy(stick_copy,kept,sizeof(stick_copy));
    if (fabsf(kept[2])<fabsf(x)) kept[2]=x;
    return stick_copy;
}
/* "Turn put back" check (Bilal's U1Look): whether the game kept the last turn shows at the next call; a
 * camera that puts its direction back gets the stick for half a second after 3 such turns in a row. */
typedef struct {
    const char *name;
    const unsigned char *camera; /* the camera the last checked turn went to (NULL: nothing to check) */
    float before, after;         /* its heading (radians) before and after that turn */
    unsigned lost;               /* turns in a row the game did not keep */
    uint64_t stick_until;        /* ms: the mouse is the stick until then */
    unsigned turns, kept, dropped, fallbacks;
    double taken[2];
    int loose;   /* U2/U3 follow: more than half taken back counts, turns from 0.17 degrees checked (chase cameras); the others: 80%, 1 degree */
} LookCheck;
static int look_ready_check(LookCheck *s, const unsigned char *camera, float heading, uint64_t now) {
    if (s->camera==camera) {
        const float turn=fabsf(wrap_angle(s->after-s->before));
        const float from_before=fabsf(wrap_angle(heading-s->before));
        const float from_after=fabsf(wrap_angle(heading-s->after));
        /* (more than half of the turn taken back counts: U3's chase cameras (chapter 3, young Drake on the stairs) pull
         * the direction back to their path every frame and kept ~10% of each mouse turn, which only ever read as kept) */
        const float back=s->loose ? 0.5f : 0.2f, away=s->loose ? 0.5f : 0.8f;
        if (from_before<back*turn && from_after>away*turn) {
            ++s->dropped;
            if (++s->lost>=3) {
                s->lost=0;
                s->stick_until=now+500;
                ++s->fallbacks;
                if (look_debug()) {
                    printf("Mouse look debug: %s: the game put the direction back 3 times: the mouse is the stick for 0.5 s\n",s->name);
                    fflush(stdout);
                }
            }
        } else {
            ++s->kept;
            s->lost=0;
        }
    }
    s->camera=NULL;
    return now>=s->stick_until;
}
/* (one camera at a time: a call for another camera, one blending out, leaves the pending check alone) */
static int look_ready(LookCheck *s, const unsigned char *camera, float heading, uint64_t now) {
    if (s->camera && s->camera!=camera) return now>=s->stick_until;
    return look_ready_check(s,camera,heading,now);
}
/* Turns a direction about +Y and keeps the turn for the check at the next call (only turns of 1 degree or
 * more are checked: smaller ones are too close to the game's own swing). */
static void checked_turn(LookCheck *s, const unsigned char *camera, float *dir, float dx, float per_count) {
    const float before=atan2f(dir[0],dir[2]);
    rotate_look(dir,dx,per_count);
    ++s->turns;
    const float after=atan2f(dir[0],dir[2]);
    if (fabsf(wrap_angle(after-before))>=(s->loose ? 0.003f : 0.01745f)) {   /* (loose: 0.17 degrees, a slow move at 144 FPS turns ~0.5 a frame) */
        s->camera=camera;
        s->before=before;
        s->after=after;
    }
}
/* A direction the mouse can turn: finite, about unit length and not steeper than ~78 degrees. */
static int aim_usable(const float *dir) {
    const float horizontal=dir[0]*dir[0]+dir[2]*dir[2];
    const float length=horizontal+dir[1]*dir[1];
    return isfinite(length) && length>0.81f && length<1.21f && horizontal>=0.04f;
}
static void aim_limits(float lo, float hi, float *out_lo, float *out_hi) {
    *out_lo=isfinite(lo) && lo<=-1.0f && lo>=-89.0f ? lo : -80.0f;
    *out_hi=isfinite(hi) && hi>=1.0f && hi<=89.0f ? hi : 80.0f;
}
/* Pitches a direction (x, y, z, 0) by -dy counts (mouse back = down), kept inside lo..hi degrees (never
 * pushed further out when it already is). */
static void pitch_dir(float *dir, float dy, float per_count, float lo, float hi) {
    const float length=sqrtf(dir[0]*dir[0]+dir[1]*dir[1]+dir[2]*dir[2]);
    const float horizontal=sqrtf(dir[0]*dir[0]+dir[2]*dir[2]);
    if (!(length>0.0f) || !(horizontal>1e-4f)) return;
    const float pitch=atan2f(dir[1],horizontal);
    float next=pitch-dy*per_count*look_invert();
    lo*=0.017453292f;
    hi*=0.017453292f;
    if (next>hi && next>pitch) next=pitch>hi ? pitch : hi;
    if (next<lo && next<pitch) next=pitch<lo ? pitch : lo;
    const float c=cosf(next)*length/horizontal;
    dir[0]*=c;
    dir[2]*=c;
    dir[1]=sinf(next)*length;
}
/* ---- the aim frame: the up axis the game's aim function turns about ------------------------------------------------
 * (read 2026-11-22 from the code, 1.02 and 1.00 alike) U3's shared aim function (1.02 0x9285c0, 1.00 0x317740) gets the
 * up axis it turns the aim about and measures its elevation from (r9): the aim camera passes its + 0x11f0, the hanging
 * aim camera the up axis of its input's orientation (input + 0x10, a quaternion: (2(xy-wz), 1-2(x^2+z^2), 2(yz+wx))).
 * Standing on a level floor that is +Y. Hanging on the hulk lying on its side in chapter 12 (#315,
 * grave-02-hollowhulk-vert-combat-start) it leans with Drake, so the stick turned the aim about the leaning axis while
 * the mouse turned it about +Y with world elevation limits and a world steepness test (a steep aim went to the stick).
 * BB_MOUSELOOK_AIM_FRAME=1 (default): the mouse turns these aims in the game's own frame: yaw about the up axis, pitch
 * toward it, limits and the steepness test measured from it (on a level floor exactly the old turn). 0: about +Y. */
KNOB(aim_frame_on,"BB_MOUSELOOK_AIM_FRAME",1)
typedef struct { float u[3], x[3], z[3]; int tilted; } AimFrame;
static float dot3(const float *a, const float *b) { return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; }
static void cross3(const float *a, const float *b, float *out) {
    out[0]=a[1]*b[2]-a[2]*b[1];
    out[1]=a[2]*b[0]-a[0]*b[2];
    out[2]=a[0]*b[1]-a[1]*b[0];
}
/* The frame of an up axis (NULL, not about unit length or the switch off: the world's, +Y). x and z span the plane
 * across it, laid as the world's X and Z are about +Y (x = up cross z), so the heading atan2(d.x, d.z) and the turn's
 * sign are those of rotate_look; z is the world's Z laid into that plane (X when the up axis is near Z). */
static void aim_frame(AimFrame *f, const float *up) {
    static const float wx[3]={1.0f,0.0f,0.0f}, wy[3]={0.0f,1.0f,0.0f}, wz[3]={0.0f,0.0f,1.0f};
    memcpy(f->u,wy,sizeof(wy)); memcpy(f->x,wx,sizeof(wx)); memcpy(f->z,wz,sizeof(wz));
    f->tilted=0;
    if (!up || !aim_frame_on()) return;
    const float n=sqrtf(dot3(up,up));
    if (!isfinite(n) || fabsf(n-1.0f)>0.05f) return;
    const float u[3]={up[0]/n,up[1]/n,up[2]/n};
    if (u[1]>0.99999f) return;   /* (level: the world's frame, exactly the old turn) */
    float r[3];
    const float k=dot3(wz,u);
    for (int i=0;i<3;++i) r[i]=wz[i]-k*u[i];
    float len=sqrtf(dot3(r,r));
    if (len>0.3f) {
        for (int i=0;i<3;++i) f->z[i]=r[i]/len;
        cross3(u,f->z,f->x);
    } else {
        const float kx=dot3(wx,u);
        for (int i=0;i<3;++i) r[i]=wx[i]-kx*u[i];
        len=sqrtf(dot3(r,r));
        if (!(len>0.3f)) return;
        for (int i=0;i<3;++i) f->x[i]=r[i]/len;
        cross3(f->x,u,f->z);
    }
    memcpy(f->u,u,sizeof(u));
    f->tilted=1;
}
static float frame_heading(const AimFrame *f, const float *d) { return atan2f(dot3(d,f->x),dot3(d,f->z)); }
static float frame_elevation(const AimFrame *f, const float *d) {
    const float a=dot3(d,f->x), b=dot3(d,f->z);
    return atan2f(dot3(d,f->u),sqrtf(a*a+b*b));
}
/* The leaning of the frame's up axis from +Y, degrees (trace). */
static float frame_tilt(const AimFrame *f) { return acosf(f->u[1]>1.0f ? 1.0f : f->u[1]<-1.0f ? -1.0f : f->u[1])*57.29578f; }
/* aim_usable in the frame: about unit length and not steeper than ~78 degrees from the plane across the up axis. */
static int frame_usable(const AimFrame *f, const float *d) {
    const float a=dot3(d,f->x), b=dot3(d,f->z), h=dot3(d,f->u);
    const float across=a*a+b*b, length=across+h*h;
    return isfinite(length) && length>0.81f && length<1.21f && across>=0.04f;
}
/* rotate_look about the frame's up axis. */
static void frame_yaw(const AimFrame *f, float *d, float dx, float per_count) {
    const float angle=-dx*per_count, c=cosf(angle), s=sinf(angle);
    const float a=dot3(d,f->x), b=dot3(d,f->z), h=dot3(d,f->u);
    const float a2=a*c+b*s, b2=b*c-a*s;
    for (int i=0;i<3;++i) d[i]=a2*f->x[i]+b2*f->z[i]+h*f->u[i];
}
/* pitch_dir in the frame: elevation from the plane across the up axis, kept inside lo..hi degrees. */
static void frame_pitch(const AimFrame *f, float *d, float dy, float per_count, float lo, float hi) {
    const float a=dot3(d,f->x), b=dot3(d,f->z), h=dot3(d,f->u);
    const float length=sqrtf(a*a+b*b+h*h), across=sqrtf(a*a+b*b);
    if (!(length>0.0f) || !(across>1e-4f)) return;
    const float pitch=atan2f(h,across);
    float next=pitch-dy*per_count*look_invert();
    lo*=0.017453292f;
    hi*=0.017453292f;
    if (next>hi && next>pitch) next=pitch>hi ? pitch : hi;
    if (next<lo && next<pitch) next=pitch<lo ? pitch : lo;
    const float c=cosf(next)*length/across, h2=sinf(next)*length;
    for (int i=0;i<3;++i) d[i]=a*c*f->x[i]+b*c*f->z[i]+h2*f->u[i];
}
/* checked_turn in the frame (headings about its up axis). */
static void frame_checked_turn(LookCheck *s, const unsigned char *camera, const AimFrame *f, float *dir, float dx,
                               float per_count) {
    const float before=frame_heading(f,dir);
    frame_yaw(f,dir,dx,per_count);
    ++s->turns;
    const float after=frame_heading(f,dir);
    if (fabsf(wrap_angle(after-before))>=(s->loose ? 0.003f : 0.01745f)) {
        s->camera=camera;
        s->before=before;
        s->after=after;
    }
}

/* ---- the follow cameras' position spring, Uncharted 2 and 3 (opt-in) ------------------------------------------ */
/* (measured 2026-11-14, as Uncharted 1's, u1_spring_yaw) CameraFollow2::DoCameraSmoothing moves the shown camera
 * position m_smoothedCameraPos (U2 + 0x9d70, velocity + 0x9d60; U3 + 0x7680, + 0x7670) toward the target position
 * (U2 + 0x9d50, U3 + 0x7650) with a critically damped spring, and the view looks from it at the player: a mouse turn
 * showed 67-118 ms late (U1 ~100 ms). The target comes from the look direction (U2 + 0x9ec0, U3 + 0x78c0, what the
 * mouse turns) and the vertical curve position (U2 + 0x9e60, U3 + 0x7874):
 *   U2  pivot + (dir.x * o.x, o.y, dir.z * o.x) * scale(+ 0x9e58), o = the curve at the position (vtable + 0x1c8)
 *   U3  vtable + 0x2a8 (out, camera, pivot, dir, position, scale(+ 0x7740)) = pivot + curve terms
 * BB_MOUSELOOK_U2_SPRING_FIX=1 / BB_MOUSELOOK_U3_SPRING_FIX=1: a mouse turn moves the smoothed position by the
 * target's change (the game's own functions, the pivot cancels), so the view takes it in the frame it is made, 1:1.
 * A direction the game puts back at its next update (chase cameras pull it back each frame) takes that part of the
 * move back too (spring_settle). Off: the games' own behaviour, unchanged. */
KNOB(u2_spring_fix,"BB_MOUSELOOK_U2_SPRING_FIX",0)
KNOB(u3_spring_fix,"BB_MOUSELOOK_U3_SPRING_FIX",0)
typedef ABI void *(*U2CurveFn)(float *out, void *camera, float position);
typedef ABI void *(*U3TargetFn)(float *out, void *camera, const float *pivot, const float *dir, float position, float scale);
typedef struct {
    const unsigned char *camera;
    float move[3];       /* the turn's part of the last move given (world units) */
    float before, after; /* the direction's heading (radians) before and after that turn */
    uint64_t at_us;      /* when */
    int64_t frame;       /* the game's clock then (-1: unknown) */
} SpringMove;
static SpringMove u2_spring_last[4], u3_spring_last[4];   /* one per camera (the cameras of a blend) */
static SpringMove *spring_slot(SpringMove *table, const unsigned char *camera, int create) {
    SpringMove *oldest=&table[0];
    for (unsigned i=0;i<4;++i) {
        if (table[i].camera==camera) return &table[i];
        if (table[i].at_us<oldest->at_us) oldest=&table[i];
    }
    return create ? oldest : NULL;
}
/* The game's function in a vtable slot when it is the follow camera's own (expected: image offset), else 0. */
static uintptr_t follow_fn(const unsigned char *camera, unsigned slot, uint64_t expected) {
    const uintptr_t *vt=*(const uintptr_t *const *)camera;
    const uintptr_t fn=vt ? vt[slot/8] : 0;
    return expected && fn==(uintptr_t)(image+expected) ? fn : 0;
}
/* The target position less the pivot, for a direction and curve position; 0: not available. */
static int u2_target_offset(unsigned char *camera, const float *dir, float position, float *out) {
    const uintptr_t fn=follow_fn(camera,0x1c8,u2->curve);
    const float scale=*(const float *)(camera+0x9e58);
    if (!fn || !isfinite(scale) || scale<=0.0f || scale>20.0f) return 0;
    _Alignas(16) float o[4];
    ((U2CurveFn)fn)(o,camera,position);
    out[0]=dir[0]*o[0]*scale;
    out[1]=o[1]*scale;
    out[2]=dir[2]*o[0]*scale;
    return isfinite(out[0]) && isfinite(out[1]) && isfinite(out[2]);
}
static int u3_target_offset(unsigned char *camera, const float *dir, float position, float *out) {
    const uintptr_t fn=follow_fn(camera,0x2a8,u3->target);
    const float scale=*(const float *)(camera+0x7740);
    if (!fn || !isfinite(scale) || scale<=0.0f || scale>20.0f) return 0;
    _Alignas(16) float pivot[4]={0.0f,0.0f,0.0f,0.0f}, d[4]={dir[0],dir[1],dir[2],0.0f}, o[4];
    ((U3TargetFn)fn)(o,camera,pivot,d,position,scale);
    memcpy(out,o,3*sizeof(float));
    return isfinite(out[0]) && isfinite(out[1]) && isfinite(out[2]);
}
/* BB_MOUSE_TRACE: once per game, the follow camera's vtable slot and where its look direction is (diagnosis). */
static void follow_slot_trace(const char *game, const unsigned char *camera, const float *look, unsigned slot) {
    static int logged[2];
    const int g=game[1]=='3';
    if (!trace_file || logged[g] || !camera) return;
    logged[g]=1;
    const uintptr_t *vt=*(const uintptr_t *const *)camera;
    pthread_mutex_lock(&trace_lock);
    fprintf(trace_file,"# %s follow vtable %#llx +%#x %#llx, look at camera + %#llx\n",game,
            (unsigned long long)((uintptr_t)vt-(uintptr_t)image),slot,(unsigned long long)(vt ? vt[slot/8]-(uintptr_t)image : 0),
            (unsigned long long)((const unsigned char *)look-camera));
    pthread_mutex_unlock(&trace_lock);
}
/* Before the mouse turns this camera: the part of the last move whose turn the game took back goes back. */
static void spring_settle(SpringMove *table, unsigned char *camera, unsigned pos, const float *dir, int64_t frame) {
    SpringMove *m=spring_slot(table,camera,0);
    if (!m) return;
    m->camera=NULL;
    /* only at this camera's next frame (an aim turn, a load or a camera made anew in between: nothing to compare) */
    const uint64_t age=now_us()-m->at_us;
    if (age>60000 || (frame>=0 && m->frame>=0 && frame==m->frame)) return;
    const float turn=wrap_angle(m->after-m->before);
    if (fabsf(turn)<1e-5f) return;
    float kept=wrap_angle(atan2f(dir[0],dir[2])-m->before)/turn;
    if (!isfinite(kept) || kept>=0.98f) return;    /* kept (the game's own swing on top is the spring's) */
    if (kept<0.0f) kept=0.0f;
    float *p=(float *)(camera+pos);
    for (unsigned i=0;i<3;++i) p[i]-=m->move[i]*(1.0f-kept);
}
/* Where a game keeps its follow camera's spring: the smoothed position and its velocity, the target and the pivot the
 * target circles (the view looks from the smoothed position at it: U3 measured within 0.001 degrees). */
typedef struct { unsigned pos, vel, target, pivot; int rotate, target_late; } SpringFields;
/* rotate: the position turns about the pivot (U3: its view looks exactly at + 0xfd0, and in front of walls its target
 * is pulled in, so a move by the target's change left a turn ~5% short); 0: it moves by the target's change (U2: exact,
 * measured; its pivot field is not exactly the centre). target_late: the smoothing runs before the target is made
 * again from the turned direction, so last frame's target turns with it (U3). */
static const SpringFields u2_spring_fields={0x9d70,0x9d60,0x9d50,0x12a0,0,0}, u3_spring_fields={0x7680,0x7670,0x7650,0xfd0,1,1};
/* The target's distance from the pivot over the target function's offset a (U3 pulls the target in toward the pivot in
 * front of walls after its target function: k 0.31-0.95 in the ch2 alley; U2 1), from last frame's target and pivot,
 * when they line up with a (else 0: no move this frame). */
static float spring_pull(const unsigned char *camera, const SpringFields *g, const float *a) {
    const float *t=(const float *)(camera+g->target), *p=(const float *)(camera+g->pivot);
    const float dx=t[0]-p[0], dz=t[2]-p[2];
    const float la=sqrtf(a[0]*a[0]+a[2]*a[2]), ld=sqrtf(dx*dx+dz*dz);
    if (!(la>0.05f) || !isfinite(ld)) return 0.0f;
    const float cross=fabsf(dx*a[2]-dz*a[0])/la, dot=dx*a[0]+dz*a[2];
    if (dot<=0.0f || cross>0.05f*la+0.02f) return 0.0f;
    const float k=ld/la;
    return k<1.2f ? k : 0.0f;
}
/* After the mouse turned dir from dir_before (and the curve position from position_before): the smoothed position and
 * its velocity turn about the pivot by the turn (as the target does; a radial lag, the spring following a wall pull,
 * stays radial), and move by the rest of the target's change (the curve position: height and distance). */
static void spring_follow(SpringMove *table, unsigned char *camera, const SpringFields *g,
                          int (*offset)(unsigned char *, const float *, float, float *), const float *dir_before,
                          const float *dir, float position_before, float position, int64_t frame) {
    float a[3], b[3];
    if (!offset(camera,dir_before,position_before,a) || !offset(camera,dir,position,b)) return;
    const float k=g->rotate ? spring_pull(camera,g,a) : 1.0f;
    if (!(k>0.0f)) return;
    float *p=(float *)(camera+g->pos), *v=(float *)(camera+g->vel);
    const float *c=(const float *)(camera+g->pivot);
    for (unsigned i=0;i<3;++i) if (!isfinite(p[i]) || !isfinite(v[i]) || !isfinite(c[i])) return;
    const float angle=wrap_angle(atan2f(dir[0],dir[2])-atan2f(dir_before[0],dir_before[2]));
    float r[3]={p[0]-c[0],0.0f,p[2]-c[2]}, ra[3]={a[0],0.0f,a[2]};
    if (r[0]*r[0]+r[2]*r[2]>400.0f) return;
    rotate_xz(r,angle);
    rotate_xz(ra,angle);
    float next[3]={c[0]+r[0]+(b[0]-ra[0])*k,p[1]+(b[1]-a[1])*k,c[2]+r[2]+(b[2]-ra[2])*k};
    if (!g->rotate) for (unsigned i=0;i<3;++i) next[i]=p[i]+b[i]-a[i];
    float move[3];
    for (unsigned i=0;i<3;++i) move[i]=next[i]-p[i];
    const float p0[3]={p[0],p[1],p[2]};
    if (!isfinite(move[0]) || !isfinite(move[1]) || !isfinite(move[2]) || move[0]*move[0]+move[1]*move[1]+move[2]*move[2]>400.0f)
        return;
    memcpy(p,next,sizeof(next));
    if (g->rotate) rotate_xz(v,angle);
    if (g->target_late) {
        float *t=(float *)(camera+g->target);
        float rt[3]={t[0]-c[0],0.0f,t[2]-c[2]};
        rotate_xz(rt,angle);
        t[0]=c[0]+rt[0]+(b[0]-ra[0])*k;
        t[1]+=(b[1]-a[1])*k;
        t[2]=c[2]+rt[2]+(b[2]-ra[2])*k;
    }
    if (trace_file) {
        pthread_mutex_lock(&trace_lock);
        fprintf(trace_file,"%.4f spr %p %.4f %.4f %.4f | turn %.3f k %.3f\n",trace_seconds(),(const void *)camera,move[0],move[1],
                move[2],angle*57.29578f,k);
        pthread_mutex_unlock(&trace_lock);
    }
    SpringMove *m=spring_slot(table,camera,1);
    m->camera=camera;
    /* the turn's part (the curve position's part is not checked: the settle looks at the heading only) */
    if (g->rotate) { m->move[0]=c[0]+r[0]-p0[0]; m->move[1]=0.0f; m->move[2]=c[2]+r[2]-p0[2]; }
    else { m->move[0]=ra[0]-a[0]; m->move[1]=0.0f; m->move[2]=ra[2]-a[2]; }
    m->before=atan2f(dir_before[0],dir_before[2]);
    m->after=atan2f(dir[0],dir[2]);
    m->at_us=now_us();
    m->frame=frame;
}

/* ---- Uncharted 3 -------------------------------------------------------------------------------- */
/* (Bilal) Camera input (camera, look direction, stick input, ...): yaw rotates the look direction about +Y
 * by -stickX * ramp * scale * dt degrees; pitch is a 0..1 position on the camera's vertical curve, stepped
 * by the game's own function (camera + 0x7750, pitch, delta) with delta = speed(0x7588) * dt * stickY *
 * scale(0x7608). The mouse goes through the same paths without the ramp, dead zone or speed cap; the
 * vertical step per count matches the horizontal one through the stick rates' ratio. 1.00: the stick is
 * read through two small functions that apply the invert options (same fields), and the clock struct comes
 * as the 7th argument instead of from a global. */
typedef ABI float (*U3PitchStep)(void *limits, float pitch, float delta);
static FrameTurn u3_frame, u2_frame;
static const unsigned char *u3_clock_last;
static const unsigned char *u3_clock_struct(const uint64_t *regs) {
    if (u3g.clock_base) return u3g.clock_base;
    const unsigned char *p=(const unsigned char *)(uintptr_t)regs[26]; /* [rsp + 8] at the entry: regs[25] is the return address */
    if (p && (uintptr_t)p>0x10000) u3_clock_last=p;
    return u3_clock_last;
}
/* The games' clocks (300 per second, read once per frame: it advances every frame up to 300 FPS) for FrameTurn. */
static int64_t u3_clock_ticks(void) {
    /* (1.00: the clock struct is an argument of the follow input, and the value there did not advance per frame; the
     * cover hook has no such argument: no clock, FrameTurn's time rule) */
    return u3g.clock_base ? *(const int *)(u3g.clock_base+0x194) : -1;
}
static int64_t u2_clock_ticks(void) { return u2g.clock_base ? *(const int *)(u2g.clock_base+0x184) : -1; }
/* The follow cameras' invert options of a player (u3_invert_flags; the aim's release share). */
static const int *u3_follow_invert_flags(int player) {
    const unsigned char *options=*u3g.options;
    if (!options || player<0 || player>3) return NULL;
    static _Thread_local int flags[2];
    flags[0]=*(const int *)(options+player*4+0x4c50);
    flags[1]=*(const int *)(options+player*4+0x4c58);
    return flags;
}
static const int *u3_invert_flags(const unsigned char *camera) {
    const unsigned char *options=*u3g.options;
    const int player=*(const int *)(camera+0xe4);
    if (!options || player<0 || player>3) return NULL;
    static _Thread_local int flags[2];
    flags[0]=*(const int *)(options+player*4+0x4c50);
    flags[1]=*(const int *)(options+player*4+0x4c58);
    return flags;
}
/* Diagnosis builds only (-DBB_MOUSE_DUMP_BUILD): */
#ifdef BB_MOUSE_DUMP_BUILD
/* BB_MOUSE_DUMP=<file> (diagnosis): the follow camera object at each input call (first 4000 calls after the first
 * mouse movement): records of double time, uint64 camera, uint32 size, then the bytes. */
static void camera_dump(const unsigned char *camera, unsigned size) {
    static FILE *f;
    static int state; /* 0 unchecked, 1 on, 2 off */
    static unsigned calls;
    if (state==0) { const char *e=getenv("BB_MOUSE_DUMP"); f=e && *e ? fopen(e,"wb") : NULL; state=f ? 1 : 2; }
    if (state!=1 || !camera || !dump_armed) return;
    if (++calls>4000) { fclose(f); state=2; return; }
    const double t=trace_seconds();
    const uint64_t c=(uint64_t)(uintptr_t)camera;
    fwrite(&t,8,1,f); fwrite(&c,8,1,f); fwrite(&size,4,1,f); fwrite(camera,1,size,f);
}
#else
#define camera_dump(camera,size) ((void)0)
#endif
/* ---- Uncharted 3: the game's recentre after an aim (horse, mounts) -------------------------------------------------
 * (measured 2026-11-14 with no mouse code) At an aim release the walking
 * camera blends in from the game's own heading and the game then eases that heading toward the horse's at up to ~190
 * degrees/s, 12-18 degrees off the picture the aim left; a quick re-aim starts from that eased heading, +7-9 degrees a
 * cycle. BB_MOUSELOOK_U3_HOLD=1 (default): for 1 s after an aim release the follow cameras are kept on the heading the
 * aim left (the U3 aim hook's last direction; mouse turns meanwhile move it), and their steering notes say the player
 * steers (the game's swing behind the mount waits). A re-press within that second keeps them on it until the aim
 * camera runs, so the next aim starts where the player was looking; a quick re-aim keeps the same heading. Any follow
 * camera, but only while the player rides (horse, jetski: u3_hold_mount_update; on foot the original recentre behind
 * Drake stays unless BB_U3_AIM_HOLD_FOOT=1): it only acts when the game moved the heading itself, gives up beyond 40
 * degrees, and the right stick (a pad) ends it. 0: the game's own recentre (as before). */
/* BB_U3_AIM_HOLD: 1 (default) the hold above; 2 = "what you see": the game's recentre stays (the camera swings back behind
 * the mount after an aim, as in the original), but every new aim starts exactly from the heading the picture shows at
 * the press (bbgpu_camera_yaw, the camera last rendered), so no aim starts off the picture and nothing adds up;
 * 0: the game's own behaviour. */
static int u3_hold_mode(void) {
    static int v=-1;
    if (v<0) { const char *e=getenv("BB_U3_AIM_HOLD"); v=e && *e ? atoi(e) : 1; if (v<0 || v>2) v=1; if (!runtime_mouselook_enabled()) v=0; }
    return v;
}
static int u3_hold_fix(void) { return u3_hold_mode()!=0; }
/* BB_U3_AIM_HOLD_FOOT: 0 (default) the hold, the re-aim alignment and mode 2 act only while the player rides (the hold
 * was made for the ch20 horse; on foot the original game eases the camera back behind Drake after an aim and that stays);
 * 1: everywhere, as before 2026-12-06. The gate is the player's state (u3_hold_mount_update, below). */
KNOB(u3_hold_foot,"BB_U3_AIM_HOLD_FOOT",0)
/* BB_MOUSELOOK_U3_HOLD_MS: 0 (default) = the heading is kept until the player turns the camera (the mouse moves the kept
 * heading; the right stick, a cut of 40 degrees or more, or 0.3 s without a follow camera end it), as a mouse camera stays
 * where it was put; > 0: kept only that long (the game's recentre after it). Only when the mouse is the input. */
static int u3_hold_ms(void) {
    static int v=-1;
    if (v<0) { const char *e=getenv("BB_MOUSELOOK_U3_HOLD_MS"); v=e && *e ? atoi(e) : 0; if (v<0) v=0; }
    return v;
}
static struct {
    float aim_heading;     /* the heading the U3 aim hook left (radians, atan2(x, z)) */
    uint64_t aim_us;       /* when, 0: none */
    int was_aiming;        /* the aim cameras had the mouse at the last follow call */
    float target;          /* the heading the follow cameras are kept on */
    uint64_t follow_us;    /* the last follow camera call while holding */
    uint64_t player_us;    /* the last mouse turn of a held follow camera */
    uint64_t sample_us;    /* the rendered frame the correction was worked out from */
    unsigned sample_id;
    float frame_corr;      /* that frame's correction (radians) */
    const unsigned char *corr_cam[4];
    unsigned corr_id[4], corr_next;
    uint64_t until_us;     /* the window's end (0: off) */
    unsigned held, released;
    int mounted;           /* the gate: the player rides (or BB_U3_AIM_HOLD_FOOT=1), u3_hold_mount_update */
    uint32_t state;        /* the player's last state name (string id), 0: not read */
    uint64_t state_us;     /* when it was read */
} u3_hold;
/* The U3 aim hook, at every call (it runs while aiming and through the blend-out; the follow hook does not run while
 * aiming): the heading the aim leaves, and the release, which arms the window. The target is the picture's heading
 * (u3_shown_heading for the follow cameras). */
static void u3_hold_aim_call(const float *dir, int aim_now) {
    if (!u3_hold_fix()) return;
    const uint64_t now=now_us();
    if (aim_now && dir && aim_usable(dir)) {
        u3_hold.aim_heading=atan2f(dir[0],dir[2]);   /* (the picture's heading while aiming: rendered = aim, measured) */
        u3_hold.aim_us=now;
    }
    if (!aim_now && u3_hold.was_aiming && u3_hold.aim_us && now-u3_hold.aim_us<200000 && u3_hold_mode()==1 && u3_hold.mounted) {
        u3_hold.target=u3_hold.aim_heading;
        u3_hold.until_us=u3_hold_ms()>0 ? now+(uint64_t)u3_hold_ms()*1000u : UINT64_MAX;
        u3_hold.follow_us=now;
        ++u3_hold.released;
        if (look_debug()) { printf("Mouse look debug: U3 aim released: follow cameras kept on %.1f for 1 s\n",u3_hold.target*57.29578f); fflush(stdout); }
    }
    u3_hold.was_aiming=aim_now;
}
/* A re-press inside the window: the game makes a new aim camera, and it starts from the game's own heading, not from the
 * follow camera (measured h7 hand trace, horse: the follow kept on the target, the old aim instance on it too, the new
 * one 12 degrees off). Each aim camera that first runs within 0.3 s of such a press is turned once onto the heading the
 * last aim left (yaw only, before the mouse turns it; beyond 40 degrees it is left alone). */
/* The rendered camera's heading (degrees, bbgpu_camera_yaw) in the aim direction's terms (radians, atan2(x, z)):
 * calibrated 2026-11-22 on the horse ride: rendered yaw minus the aim hook's heading, median 0.00 (p10 -0.07, p90 0.37 deg), 297 calls. */
#define U3_SHOWN_SIGN 1.0f
#define U3_SHOWN_OFFSET 0.0f
static struct {
    uint64_t until_us;           /* aligning new aim cameras until then */
    unsigned press;
    float heading;               /* aim heading (radians) to start from */
    int was_aiming;
    struct { const unsigned char *camera; unsigned press; } seen[8];
    unsigned aligned;
    unsigned done_press;         /* the press whose first new aim camera is aligned */
} u3_align;
static void u3_hold_align(const unsigned char *camera, float *dir) {
    if (!u3_hold_fix() || !camera || !dir) return;
    const uint64_t now=now_us();
    const int aim_now=aiming();
    if (!u3_hold.mounted) { u3_align.until_us=0; u3_align.was_aiming=aim_now; return; }   /* (on foot: the game's own aim start) */
    if (aim_now && !u3_align.was_aiming) {
        if (u3_hold_mode()==1 && u3_hold.until_us && now<u3_hold.until_us) {
            u3_align.until_us=now+300000;
            ++u3_align.press;
            u3_align.heading=u3_hold.target;
        } else if (u3_hold_mode()==2) {
            float yaw=0.0f; double age=1.0;
            if (bbgpu_camera_yaw(&yaw,&age) && age<0.1) {
                u3_align.until_us=now+300000;
                ++u3_align.press;
                u3_align.heading=wrap_angle(U3_SHOWN_SIGN*yaw*0.017453292f+U3_SHOWN_OFFSET);
            }
        }
    }
    u3_align.was_aiming=aim_now;
    if (!aim_now || !u3_align.until_us || now>=u3_align.until_us || !aim_usable(dir)) return;
    int slot=-1;
    for (int i=0;i<8;++i) if (u3_align.seen[i].camera==camera && u3_align.seen[i].press==u3_align.press) return;   /* (done) */
    for (int i=0;i<8 && slot<0;++i) if (u3_align.seen[i].press!=u3_align.press) slot=i;
    if (slot<0) return;
    u3_align.seen[slot].camera=camera;
    u3_align.seen[slot].press=u3_align.press;
    /* the first new aim camera of the press starts on the press's heading; later ones continue from the heading the last
     * aim camera of this press left (it has the mouse turns made since the press; the scripted ride showed a quick move
     * at the press lost when a second instance was put back on the press's heading) */
    const float to=u3_align.done_press==u3_align.press ? u3_hold.aim_heading : u3_align.heading;
    const float err=wrap_angle(to-atan2f(dir[0],dir[2]));
    if (fabsf(err)>0.6981f) return;
    rotate_xz(dir,err);
    u3_align.done_press=u3_align.press;
    ++u3_align.aligned;
    if (look_debug()) { printf("Mouse look debug: U3 re-aim: new aim camera turned %.1f deg onto the held heading\n",err*57.29578f); fflush(stdout); }
    if (trace_file) {
        pthread_mutex_lock(&trace_lock);
        fprintf(trace_file,"%.4f u3A %p turned %.3f\n",trace_seconds(),(const void *)camera,err*57.29578f);
        pthread_mutex_unlock(&trace_lock);
    }
}
/* The follow camera's spring state (shown position + 0x7680 and its velocity + 0x7670) turned about the point it looks at
 * (+ 0xfd0, measured 2026-11-14) with its look direction, so the picture takes the hold at once. */
static void u3_hold_spring(unsigned char *camera, float angle) {
    float *pos=(float *)(camera+0x7680), *vel=(float *)(camera+0x7670);
    const float *pivot=(const float *)(camera+0xfd0);
    for (unsigned i=0;i<3;++i) if (!isfinite(pos[i]) || !isfinite(vel[i]) || !isfinite(pivot[i])) return;
    float r[3]={pos[0]-pivot[0],0.0f,pos[2]-pivot[2]};
    if (r[0]*r[0]+r[2]*r[2]>400.0f) return;
    rotate_xz(r,angle);
    pos[0]=pivot[0]+r[0];
    pos[2]=pivot[2]+r[2];
    rotate_xz(vel,angle);
}
/* The heading a follow camera's picture has: from its smoothed position (+ 0x7680) toward the point it looks at (+ 0xfd0)
 * (measured 2026-11-14 within 0.001 deg). On the horse it is ~8 deg off the look direction + 180 (the rider framing):
 * holding the look direction left the picture 7-15 deg off the aim's, and the next aim snapped back (scripted ride h11). */
static int u3_shown_heading(const unsigned char *camera, const float *look, float *out) {
    const float *pos=(const float *)(camera+0x7680), *pivot=(const float *)(camera+0xfd0);
    const float dx=pivot[0]-pos[0], dz=pivot[2]-pos[2];
    if (look==(const float *)(camera+0x78c0) && isfinite(dx) && isfinite(dz) && dx*dx+dz*dz>0.01f && dx*dx+dz*dz<400.0f) {
        *out=atan2f(dx,dz);
        return 1;
    }
    *out=wrap_angle(atan2f(look[0],look[2])+3.14159265f);
    return 0;
}
/* At the follow camera's input, before the mouse turns it: keeps its picture on the target (and returns 1 while on). */
static int u3_hold_apply(unsigned char *camera, float *look, const float *stick, int ticks, int have_ticks) {
    if (!u3_hold_fix() || !look || !camera) return 0;
    const uint64_t now=now_us();
    if (!u3_hold.until_us) return 0;
    if (!u3_hold.mounted) { u3_hold.until_us=0; return 0; }   /* (dismounted: the game's recentre from here) */
    if (aiming()) return 0;   /* the aim camera has the mouse (a re-aim: the window waits for its release) */
    /* ends: its time (BB_MOUSELOOK_U3_HOLD_MS), the right stick (the player steers with a pad), no follow camera for 0.3 s
     * (a cutscene, a load: what comes back is a new setup) */
    const int gap=u3_hold.follow_us && now-u3_hold.follow_us>300000;
    u3_hold.follow_us=now;
    if (now>=u3_hold.until_us || gap) { u3_hold.until_us=0; return 0; }
    if (!aim_usable(look)) return 0;
    /* the right stick turns the camera itself (the game's step after this hook): the kept heading goes with it */
    float shown;
    u3_shown_heading(camera,look,&shown);
    /* The picture itself: on the horse the rendered heading is neither the follow camera's look direction nor its
     * spring-to-pivot view (h12 ride: 7-15 deg off), so the hold closes the loop on the rendered camera (bbgpu_camera_yaw,
     * one frame old): at each new rendered frame half of its error goes to every follow camera of the frame (half: the
     * frame in flight already has part of the last correction). Without a fresh rendered frame: the spring view. */
    {
        float ry=0.0f; double age=1.0;
        if (bbgpu_camera_yaw(&ry,&age) && age<0.05) {
            const uint64_t sample=now-(uint64_t)(age*1e6);
            if (!u3_hold.sample_us || sample>u3_hold.sample_us+1000) {
                u3_hold.sample_us=sample;
                ++u3_hold.sample_id;
                const float e=wrap_angle(u3_hold.target-ry*0.017453292f);
                u3_hold.frame_corr=fabsf(e)<0.6981f ? 0.5f*e : 0.0f;
            }
        }
    }
    /* the player turns (the right stick, or mouse counts within the last 150 ms: the spring is still bringing them in): the
     * kept heading follows the picture; the hold resumes when they stop */
    if ((stick && (fabsf(stick[2])>0.1f || fabsf(stick[3])>0.1f)) || (u3_hold.player_us && now-u3_hold.player_us<150000)) {
        float ry=0.0f; double age=1.0;
        u3_hold.target=bbgpu_camera_yaw(&ry,&age) && age<0.05 ? ry*0.017453292f : shown;   /* (the picture) */
        trace_extra[0]=0.0f;
        return 1;
    }
    float err=wrap_angle(u3_hold.target-shown);
    if (fabsf(err)>0.6981f) { u3_hold.until_us=0; return 0; }   /* (40 degrees: not the game's ease) */
    if (u3_hold.sample_us && now-u3_hold.sample_us<50000) {
        /* the rendered loop: each follow camera gets this frame's correction once */
        int seen=0;
        for (int i=0;i<4;++i) seen|=u3_hold.corr_cam[i]==camera && u3_hold.corr_id[i]==u3_hold.sample_id;
        err=seen ? 0.0f : u3_hold.frame_corr;
        if (!seen) { const int k=(int)(u3_hold.corr_next++%4u); u3_hold.corr_cam[k]=camera; u3_hold.corr_id[k]=u3_hold.sample_id; }
    }
    if (fabsf(err)>1e-5f) {
        rotate_xz(look,err);
        if (look==(float *)(camera+0x78c0)) u3_hold_spring(camera,err);
        ++u3_hold.held;
    }
    /* the steering notes: the game's swing behind the player / mount counts from the last steering */
    if (have_ticks) {
        camera[u3_steer_fields.steered]=1;
        *(int *)(camera+u3_steer_fields.steer_time)=ticks;
        camera[u3_steer_fields.auto_turn]=0;
    }
    trace_extra[0]=err*57.29578f;
    return 1;
}
static void u3_camera_input(unsigned char *camera, float *look, uint64_t *regs) {
    void *stick=(void *)(uintptr_t)regs[5];
    if (look_debug()) stick_debug("U3",look,stick);
    camera_dump(camera,0x7a00);
    if (look) follow_slot_trace("U3",camera,look,0x2a8);
    if (!camera) return;
    const unsigned char *clock=u3_clock_struct(regs);
    const float frame_time=clock ? *(const float *)(clock+0x19c) : 1.0f/60.0f;
    float dx=0, dy=0;
    char mode='-';
    /* the camera that takes most of each turn back (chase cameras): the mouse is the stick for a moment (LookCheck) */
    static LookCheck check={.name="U3 follow",.loose=1};
    const int ready=!look || look_ready_check(&check,camera,atan2f(look[0],look[2]),now_ms());
    int took=0;
    if (ready) took=frame_take(&u3_frame,camera,u3_clock_ticks(),&dx,&dy,&mode);
    else { look_camera_ms=now_ms(); mode='f'; }
    const float *f=(const float *)camera;
    if (mode!='s') steer_update(&u3_steer,took ? dx : 0.0f,look_scale(),frame_time,f[0x7578/4]*f[0x7604/4]*0.017453292f);
    trace_extra[0]=(float)((const unsigned char *)stick-camera); /* the kept stick's offset: 0x3c4 */
    trace_extra[1]=u3_steer.x;
    mouse_trace("u3f",camera,1,dir_heading(look),*(const float *)(camera+0x7874),dx,dy,mode);
    void *const steered=clock ? steer_camera(&u3_steer_fields,&u3_steer,camera,stick,*(const int *)(clock+0x194)) : NULL;
    mouse_steering=steering_now(&u3_steer);
    if (steered) regs[5]=(uint64_t)(uintptr_t)steered;
    const int spring=u3_spring_fix() && look==(float *)(camera+0x78c0);
    if (spring) spring_settle(u3_spring_last,camera,0x7680,look,u3_clock_ticks());
    u3_hold_mount_update(camera);
    const int hold=mode!='f' && u3_hold_apply(camera,look,(const float *)stick,clock ? *(const int *)(clock+0x194) : 0,clock!=NULL);
    if (hold) mouse_trace("u3H",camera,1,dir_heading(look),u3_hold.target*57.29578f,0.0f,0.0f,'h');
    if (!took || (dx==0.0f && dy==0.0f) || !look) return;
    const float dir_before[3]={look[0],look[1],look[2]}, position_before=*(const float *)(camera+0x7874);
    game_invert(u3_invert_flags(camera),&dx,&dy);
    const float per_count=look_scale();
    if (dx!=0.0f) {
        checked_turn(&check,camera,look,dx,per_count);
        if (hold && mode!='s') u3_hold.player_us=now_us();   /* (the player turns: u3_hold_apply follows the picture meanwhile) */
    }
    if (dy!=0.0f) {
        const float yaw_full=f[0x7578/4]*f[0x7604/4]*0.017453292f; /* rad/s at full stick */
        const float pitch_full=f[0x7588/4]*f[0x7608/4];             /* curve units/s */
        if (yaw_full>1e-4f && pitch_full>0.0f && isfinite(yaw_full) && isfinite(pitch_full)) {
            const float delta=dy*per_count*look_invert()*runtime_mouse_camera_vertical()*(pitch_full/yaw_full);
            float *pitch=(float *)(camera+0x7874);
            const float next=((U3PitchStep)(image+u3->pitch))(camera+0x7750,*pitch,delta);
            if (isfinite(next)) *pitch=next;
        }
    }
    if (spring)
        /* (turns only: with the curve position too the shown pitch went 3-19% past and back, measured) */
        spring_follow(u3_spring_last,camera,&u3_spring_fields,u3_target_offset,dir_before,look,position_before,position_before,
                      u3_clock_ticks());
}

/* ---- Uncharted 2 -------------------------------------------------------------------------------- */
/* (Bilal) Camera input with the same arguments and math as Uncharted 3's, other offsets: tuning at
 * *(camera + 0x8d00) (yaw ramp max +0x70, pitch speed +0x80), yaw scale camera + 0x9fa8, pitch scale
 * + 0x9fac, pitch at + 0x9e60 stepped by the game's function (camera, delta), which returns the new pitch. */
typedef ABI float (*U2PitchStep)(void *camera, float delta);
static void u2_camera_input(unsigned char *camera, float *look, uint64_t *regs) {
    void *stick=(void *)(uintptr_t)regs[5];
    if (look_debug()) stick_debug("U2",look,stick);
    camera_dump(camera,0xa100);
    if (look) follow_slot_trace("U2",camera,look,0x1c8);
    if (!camera) return;
    float dx=0, dy=0;
    char mode='-';
    /* the camera that takes most of each turn back (chase cameras): the mouse is the stick for a moment (LookCheck) */
    static LookCheck check={.name="U2 follow",.loose=1};
    const int ready=!look || look_ready_check(&check,camera,atan2f(look[0],look[2]),now_ms());
    int took=0;
    if (ready) took=frame_take(&u2_frame,camera,u2_clock_ticks(),&dx,&dy,&mode);
    else { look_camera_ms=now_ms(); mode='f'; }
    const float *tune=*(const float *const *)(camera+0x8d00);
    if (mode!='s' && tune) {
        const float full_rate=tune[0x70/4]**(const float *)(camera+0x9fa8)*0.017453292f;
        steer_update(&u2_steer,took ? dx : 0.0f,look_scale(),*(const float *)(u2g.clock_base+0x18c),full_rate);
    }
    trace_extra[0]=*(const float *)(camera+0x9fa0);
    trace_extra[1]=u2_steer.x;
    mouse_trace("u2f",camera,1,dir_heading(look),*(const float *)(camera+0x9e60),dx,dy,mode);
    void *const steered=steer_camera(&u2_steer_fields,&u2_steer,camera,stick,*(const int *)(u2g.clock_base+0x184));
    mouse_steering=steering_now(&u2_steer);
    if (steered) regs[5]=(uint64_t)(uintptr_t)steered;
    const int spring=u2_spring_fix() && look==(float *)(camera+0x9ec0);
    if (spring) spring_settle(u2_spring_last,camera,0x9d70,look,u2_clock_ticks());
    if (!took || (dx==0.0f && dy==0.0f) || !look) return;
    const float dir_before[3]={look[0],look[1],look[2]}, position_before=*(const float *)(camera+0x9e60);
    game_invert(u2g.invert,&dx,&dy);
    const float per_count=look_scale();
    if (dx!=0.0f) checked_turn(&check,camera,look,dx,per_count);
    if (dy!=0.0f && tune) {
        const float *f=(const float *)camera;
        const float yaw_full=tune[0x70/4]*f[0x9fa8/4]*0.017453292f;
        const float pitch_full=tune[0x80/4]*f[0x9fac/4];
        if (yaw_full>1e-4f && pitch_full>0.0f && isfinite(yaw_full) && isfinite(pitch_full)) {
            const float delta=dy*per_count*look_invert()*runtime_mouse_camera_vertical()*(pitch_full/yaw_full);
            const float next=((U2PitchStep)(image+u2->pitch))(camera,delta);
            if (isfinite(next)) *(float *)(camera+0x9e60)=next;
        }
    }
    if (spring)
        spring_follow(u2_spring_last,camera,&u2_spring_fields,u2_target_offset,dir_before,look,position_before,
                      *(const float *)(camera+0x9e60),u2_clock_ticks());
}

/* ---- aim and cover cameras, Uncharted 2 and 3 (Bilal) -------------------------------------------- */
/* While the aim button is held the games turn their aim (zoom) cameras by the right stick through a shared
 * aim function with a dead zone, a response curve and a turn rate that ramps up: the mouse as that stick
 * was slow and accelerated. The aim camera's update (rdi the camera, rsi the input) keeps its aim direction
 * (x, y, z, 0; U3 camera + 0x11e0, U2 + 0x1f30) from frame to frame and only adds the stick's turn to it,
 * so the mouse turns that direction before the update runs (with the aim sensitivity on top): yaw about +Y,
 * pitch kept inside the game's aim limits. The aim function flips the stick by the games' aim invert
 * options, so the mouse does too. The cover cameras turn their flat direction (U3 + 0x2f0, U2 + 0x1c0) and
 * pitch (degrees; U3 + 0x2e0 inside -[+0x21c]..[+0x218]; U2 + 0x1b0 inside -tune[0xc]..tune[8], tune =
 * *(camera + 0x1290)) by the stick with a ramp too; the mouse turns both the same way. */
static LookCheck u3_aim={.name="U3 aim"}, u2_aim={.name="U2 aim"};
static LookCheck u3_cover_look={.name="U3 cover"}, u2_cover_look={.name="U2 cover"};
/* U2 / U3: the aim camera takes the mouse while aiming, and also where it is the only camera running: a mounted gun
 * (U2's convoy turret runs the aim camera all the time and no follow camera; the mouse as the right stick there turned it
 * at the game's slow stick speed, the old mouse code turned the aim directly). On foot the follow camera runs every
 * frame (its hook is called while aiming too): there aiming still needs the aim button. */
/* A follow or cover camera ran in the last 250 ms: gameplay (the menu mouse keeps its gameplay-like triggers out then) */
int runtime_mouselook_camera_recent(void) { return look_camera_ms && (int64_t)(now_ms()-look_camera_ms)<250; }
static int aim_active(void) {
    return aim_buttons() || (int64_t)(now_ms()-look_camera_ms)>250;   /* (signed: a newer stamp from another thread) */
}
static int aim_take(LookCheck *s, const int *flags, float *dx, float *dy) {
    if (!aim_active() || !take_mouse(dx,dy) || (*dx==0.0f && *dy==0.0f)) return 0;
    s->taken[0]+=*dx;
    s->taken[1]+=*dy;
    game_invert(flags,dx,dy);
    return 1;
}
/* ---- the aim's blend-out, Uncharted 2 and 3 --------------------------------------------------------------------------
 * After the aim button goes up the games fade the aim camera out over ~1 s: the picture is w x the follow (or cover)
 * camera + (1 - w) x the aim camera, and the aim hooks stopped at the release while the follow camera had the mouse, so a
 * turn right after a release showed damped (U1 measured 2026-11-22: 50% / 90% of a turn in 362-402 / 533-681 ms; fixed
 * there by u1_release). BB_MOUSELOOK_AIM_RELEASE=1 (default): for 1.2 s after the release an aim camera still running
 * shares the follow cameras' frame turn (frame_take: the same counts, taken once per frame, as the cameras of a follow
 * blend and the hanging aim's fade do), yaw about the game's aim axis at the follow sensitivity with the follow
 * camera's invert options, so every camera of the fade turns alike (yaw only: the follow camera's up and down moves along
 * its arc, not by an angle). 0: the aim camera keeps still after the release (as before). */
KNOB(aim_release_on,"BB_MOUSELOOK_AIM_RELEASE",1)
static int aim_release_share(const char *hook, LookCheck *s, unsigned char *camera, float *dir, const AimFrame *frame,
                             FrameTurn *share, int64_t ticks, const int *follow_flags, float heading, float pitch) {
    const uint64_t r=aim_release_us;
    if (!aim_release_on() || !share || !r || aim_buttons() || (int64_t)(now_us()-r)>1200000) return 0;
    if (!frame_usable(frame,dir)) return 0;
    if (!look_ready(s,camera,frame_heading(frame,dir),now_ms())) {
        mouse_trace(hook,camera,1,heading,pitch,0.0f,0.0f,'f');
        return 1;
    }
    float dx=0, dy=0;
    char mode='-';
    const int took=frame_take(share,camera,ticks,&dx,&dy,&mode) && dx!=0.0f;
    mouse_trace(hook,camera,1,heading,pitch,took ? dx : 0.0f,0.0f,took ? (mode=='s' ? 'S' : 'R') : '-');
    if (!took) return 1;
    game_invert(follow_flags,&dx,&dy);
    frame_checked_turn(s,camera,frame,dir,dx,look_scale());
    return 1;
}
/* ---- Uncharted 3: the mounted gun's lead ----------------------------------------------------------------------------
 * On a mounted gun (U3 ch12 first yard, #303) the aim camera runs with no follow camera (aim_active without the button)
 * and the mouse turned the aim 1:1, but the gun turns after it at its own rate (the pad's full stick turns the aim only
 * ~46 deg/s there): a fast sweep left the crosshair far ahead of the gun (the user's spot check 2026-11-23).
 * BB_MOUSELOOK_U3_TURRET=1 (default): while the aim camera runs mounted, the aim keeps within
 * BB_MOUSELOOK_U3_TURRET_LEAD degrees (8) of the gun's heading, read from the object the aim camera follows (camera +
 * 0xb0 a handle, + 0xb8 its generation, checked at the object + 0x7c; its orientation + 0x100, a quaternion: found by a
 * dump while mounted, 2026-11-23: it trails the aim, up to 109 deg behind after a fast sweep, catching up at up to ~170
 * deg/s, 0.5-3 deg off it at rest), and the counts past
 * it are kept and given as the gun comes round (nothing lost, nothing through the stick); they are dropped when the gun
 * stops for 0.3 s (the end of its arc) or the mount ends. 0: the aim 1:1 as before. */
KNOB(u3_turret_on,"BB_MOUSELOOK_U3_TURRET",1)
static float u3_turret_lead(void) {
    static float v=-1.0f;
    if (v<0.0f) { const char *e=getenv("BB_MOUSELOOK_U3_TURRET_LEAD"); v=e && *e ? (float)atof(e) : 8.0f; if (!(v>0.5f && v<90.0f)) v=8.0f; }
    return v*0.017453292f;
}
static int mem_read(void *dst, uint64_t src, size_t size) {
    if (src<0x10000 || src>0x00007fffffffffffull) return 0;
#ifdef _WIN32
    SIZE_T got=0;
    return ReadProcessMemory(GetCurrentProcess(),(LPCVOID)(uintptr_t)src,dst,size,&got) && got==size;
#else
    memcpy(dst,(const void *)(uintptr_t)src,size);
    return 1;
#endif
}
/* The heading (radians, atan2(x, z)) of the player an aim camera follows; 0: not found. */
static int u3_player_heading(const unsigned char *camera, float *out) {
    uint64_t handle=0, object=0;
    uint32_t gen=0, object_gen=0;
    float q[4];
    if (!mem_read(&handle,(uint64_t)(uintptr_t)(camera+0xb0),8) || !mem_read(&gen,(uint64_t)(uintptr_t)(camera+0xb8),4) || !handle || !gen ||
        !mem_read(&object,handle,8) || !object || !mem_read(&object_gen,object+0x7c,4) || object_gen!=gen || !mem_read(q,object+0x100,16))
        return 0;
    const float n=q[0]*q[0]+q[1]*q[1]+q[2]*q[2]+q[3]*q[3];
    if (!isfinite(n) || fabsf(n-1.0f)>0.05f) return 0;
    const float fx=2.0f*(q[0]*q[2]+q[3]*q[1]), fz=1.0f-2.0f*(q[0]*q[0]+q[1]*q[1]);
    if (!(fx*fx+fz*fz>0.25f)) return 0;
    *out=atan2f(fx,fz);
    return 1;
}
/* The aim hold's gate (BB_U3_AIM_HOLD_FOOT=0): the player rides. The player is the object the camera follows (+ 0xb0
 * handle, + 0xb8 generation, checked at the object + 0x7c, as u3_player_heading; the game's follow settings use the
 * horse settings only when that object is the player); its state is the game's own test: player + 0x80 the state
 * machine, [0] the current state, + 0x10 its descriptor, + 0x18 the state's name (string id). The game picks the follow
 * camera's *camera-follow-settings-horse* on state RideHorse (0x2fd87916): 1.02 fn 0x4e33c0 (camera-follow.cpp) at
 * 0x4e3598..0x4e35bc reads the chain inline; 1.00 fn at 0x11cd9b calls 0x7edfa0 (the "is in state" test, the same
 * offsets). The aim camera's state switch (1.02 0x511d6a, 1.00 near 0x135000) lists RideHorse and Jetski (0xa62fcfd5)
 * among the player's states, so both count as riding. EU and US 1.02 are the same executable; 1.00 EU/US share the code
 * (u3_codes). A read that fails keeps the last answer for 1 s, then counts as on foot. */
#define U3_STATE_RIDE_HORSE 0x2fd87916u
#define U3_STATE_JETSKI 0xa62fcfd5u
static void u3_hold_mount_update(const unsigned char *camera) {
    if (!u3_hold_fix()) return;
    if (u3_hold_foot()) { u3_hold.mounted=1; return; }
    const uint64_t now=now_us();
    uint64_t handle=0, object=0, machine=0, state=0, desc=0;
    uint32_t gen=0, object_gen=0, name=0;
    const int ok=camera && mem_read(&handle,(uint64_t)(uintptr_t)(camera+0xb0),8) && mem_read(&gen,(uint64_t)(uintptr_t)(camera+0xb8),4) &&
                 handle && gen && mem_read(&object,handle,8) && object && mem_read(&object_gen,object+0x7c,4) && object_gen==gen &&
                 mem_read(&machine,object+0x80,8) && machine && mem_read(&state,machine,8) && state &&
                 mem_read(&desc,state+0x10,8) && desc && mem_read(&name,desc+0x18,4);
    int mounted=u3_hold.mounted;
    if (ok) {
        static int first=1;
        if (first) { first=0; printf("Mouse look: Uncharted 3 aim hold gate: the player's state is read (first: %08x)\n",name); fflush(stdout); }
        if (look_debug() && name!=u3_hold.state) { printf("Mouse look debug: U3 player state %08x\n",name); fflush(stdout); }
        u3_hold.state=name;
        u3_hold.state_us=now;
        mounted=name==U3_STATE_RIDE_HORSE || name==U3_STATE_JETSKI;
    } else if (!u3_hold.state_us || now-u3_hold.state_us>1000000) mounted=0;
    if (mounted!=u3_hold.mounted) {
        printf("Mouse look: Uncharted 3 aim hold: %s (player state %08x)\n",mounted ? "riding: the hold acts" : "on foot: the game's recentre",
               ok ? name : 0u);
        fflush(stdout);
        u3_hold.mounted=mounted;
    }
}
static struct {
    int active;            /* set by the U3 aim hook for this call: mounted, with the gun's heading */
    float gun;             /* radians */
    float owed;            /* counts past the lead, still to give */
    float offset;          /* the aim's heading less the gun's at rest */
    int have_offset;
    float gun_moved;       /* the gun's heading at the last time it moved */
    uint64_t moved_us, last_us;
    unsigned limited;
} u3_mount;
/* aim_input's yaw on a mounted gun: dx (counts) becomes what keeps the aim within the lead of the gun; the rest is owed. */
static void mount_limit(const AimFrame *frame, const float *dir, float *dx, float per_count) {
    const uint64_t now=now_us();
    if (u3_mount.last_us && now-u3_mount.last_us>200000) { u3_mount.owed=0.0f; u3_mount.have_offset=0; }   /* (the mount ended in between) */
    u3_mount.last_us=now;
    if (fabsf(wrap_angle(u3_mount.gun-u3_mount.gun_moved))>0.0009f) { u3_mount.gun_moved=u3_mount.gun; u3_mount.moved_us=now; }
    else if (u3_mount.owed!=0.0f && now-u3_mount.moved_us>300000) u3_mount.owed=0.0f;   /* (the gun stopped: its arc) */
    const float heading=frame_heading(frame,dir);
    /* where the aim sits on the gun at rest (Drake's facing and the aim differ by a fixed amount): learnt while the gun and
     * the mouse are still, and taken at the mount's start */
    const float rest=wrap_angle(heading-u3_mount.gun);
    if (!u3_mount.have_offset) { u3_mount.offset=rest; u3_mount.have_offset=1; }
    else if (*dx==0.0f && u3_mount.owed==0.0f && now-u3_mount.moved_us>300000 && fabsf(wrap_angle(rest-u3_mount.offset))<0.35f)
        u3_mount.offset=wrap_angle(u3_mount.offset+0.2f*wrap_angle(rest-u3_mount.offset));
    const float total=*dx+u3_mount.owed;
    if (!(per_count>0.0f) || total==0.0f) { *dx=total; u3_mount.owed=0.0f; return; }
    const float centre=wrap_angle(u3_mount.gun+u3_mount.offset);
    const float lead=u3_turret_lead();
    float rel=wrap_angle(heading-total*per_count-centre);
    float give=total;
    if (rel>lead || rel<-lead) {
        rel=rel>lead ? lead : -lead;
        give=-wrap_angle(centre+rel-heading)/per_count;
        if (give*total<0.0f) give=0.0f;   /* (never back: an aim already past the lead stays until the gun comes) */
        if (fabsf(give)>fabsf(total)) give=total;
        ++u3_mount.limited;
    }
    u3_mount.owed=total-give;
    if (fabsf(u3_mount.owed)*per_count>3.14159265f) u3_mount.owed=(u3_mount.owed>0.0f ? 3.14159265f : -3.14159265f)/per_count;
    *dx=give;
}
/* share, ticks, follow_flags: the follow cameras' frame turn, the game's clock and their invert options (the release
 * share above; share NULL: none). */
static void aim_input(const char *hook, LookCheck *s, int enabled, unsigned char *camera, float *dir, const int *flags,
                      float lo, float hi, const float *up, FrameTurn *share, int64_t ticks, const int *follow_flags) {
    aim_hook_seen();
    const float heading=dir_heading(dir), pitch=dir_pitch(dir);
    /* up: the axis the game turns this aim about (aim_frame; NULL: +Y); trace extras: the elevation from the frame's
     * plane and the frame's leaning, degrees (each path below traces once) */
    AimFrame frame;
    aim_frame(&frame,up);
    if (up) trace_vectors(hook,camera,dir,up);
    trace_extra[0]=frame_elevation(&frame,dir)*57.29578f;
    trace_extra[1]=frame_tilt(&frame);
    if (!enabled || !aim_active()) {
        if (enabled && aim_release_share(hook,s,camera,dir,&frame,share,ticks,follow_flags,heading,pitch)) return;
        s->camera=NULL;
        mouse_trace(hook,camera,1,heading,pitch,0.0f,0.0f,!enabled ? 'o' : 'r');
        return;
    }
    bbgpu_note_aiming(); /* BB_DOF=aim: no depth of field while aiming */
    if (!frame_usable(&frame,dir)) {
        s->camera=NULL;
        mouse_trace(hook,camera,1,heading,pitch,0.0f,0.0f,'u');
        return;
    }
    float dx=0, dy=0;
    if (!look_ready(s,camera,frame_heading(&frame,dir),now_ms())) {
        mouse_trace(hook,camera,1,heading,pitch,0.0f,0.0f,'f');
        return;
    }
    const int mounted=u3_mount.active && !aim_buttons();
    if (!aim_take(s,flags,&dx,&dy) && !(mounted && u3_mount.owed!=0.0f)) {
        mouse_trace(hook,camera,1,heading,pitch,0.0f,0.0f,'-');
        return;
    }
    const float per_count=look_scale();
    if (mounted) {
        const float in=dx;
        mount_limit(&frame,dir,&dx,per_count);
        if (trace_file) {
            pthread_mutex_lock(&trace_lock);
            fprintf(trace_file,"%.4f u3T gun %.3f aim %.3f in %.1f give %.1f owed %.1f offset %.2f\n",trace_seconds(),u3_mount.gun*57.29578f,
                    frame_heading(&frame,dir)*57.29578f,in,dx,u3_mount.owed,u3_mount.offset*57.29578f);
            pthread_mutex_unlock(&trace_lock);
        }
    }
    mouse_trace(hook,camera,1,heading,pitch,dx,dy,mounted ? 'm' : 'd');
    if (dx!=0.0f) frame_checked_turn(s,camera,&frame,dir,dx,per_count);
    if (dy!=0.0f) frame_pitch(&frame,dir,dy,per_count,lo,hi);
}
static const int *u3_aim_invert_flags(int player) {
    static _Thread_local int flags[2];
    flags[0]=*(const int *)(u3g.aim_invert+player*4+0x521c);
    flags[1]=*(const int *)(u3g.aim_invert+player*4+0x5224);
    return flags;
}
static void u3_aim_camera_input(unsigned char *camera) {
    if (!camera) return;
    const int player=*(const int *)(camera+0x1e0);
    if (player<0 || player>3) return;
    const float *table=(const float *)(u3g.aim_limits+player*64);
    float lo, hi;
    aim_limits(-table[2],table[3],&lo,&hi);
    u3_hold_mount_update(camera);
    u3_hold_align(camera,(float *)(camera+0x11e0));
    /* a mounted gun: the aim camera runs without the button and with no follow camera (aim_active) */
    u3_mount.active=u3_turret_on() && !aim_buttons() && aim_active() && u3_player_heading(camera,&u3_mount.gun);
    {   /* (diagnosis) BB_MOUSE_TURRET_DUMP=<file>: while mounted, every 20 ms: double time, float aim heading, uint64 object, then
         * 0x1000 bytes of the object the camera's + 0xb0 handle names and 0x1400 bytes of the camera */
        static FILE *df; static int dstate; static uint64_t dlast;
        if (!dstate) { const char *e=getenv("BB_MOUSE_TURRET_DUMP"); df=e && *e ? fopen(e,"wb") : NULL; dstate=df ? 1 : 2; }
        const uint64_t now=now_us();
        if (dstate==1 && !aim_buttons() && aim_active() && now-dlast>=20000) {
            dlast=now;
            static unsigned char obj[0x1000], cam[0x1400];
            uint64_t handle=0, object=0;
            memset(obj,0,sizeof obj);
            if (mem_read(&handle,(uint64_t)(uintptr_t)(camera+0xb0),8) && handle && mem_read(&object,handle,8) && object) mem_read(obj,object,sizeof obj);
            memcpy(cam,camera,sizeof cam);
            const double t=trace_seconds();
            const float h=dir_heading((const float *)(camera+0x11e0));
            fwrite(&t,8,1,df); fwrite(&h,4,1,df); fwrite(&object,8,1,df); fwrite(obj,1,sizeof obj,df); fwrite(cam,1,sizeof cam,df);
            fflush(df);
        }
    }
    aim_input("u3a",&u3_aim,u3_aim_on(),camera,(float *)(camera+0x11e0),u3_aim_invert_flags(player),lo,hi,
              (const float *)(camera+0x11f0),   /* (the up axis it passes to the aim function, aim_frame) */
              &u3_frame,u3_clock_ticks(),u3_follow_invert_flags(player));
    u3_mount.active=0;
    u3_hold_aim_call((const float *)(camera+0x11e0),aiming());
}
/* (read 2026-11-22, 1.02 0x45124b and 1.00 0x18cc5a) U2's aim camera calls its aim function (1.02 0x71a1b0, 1.00 0x334220)
 * as U3's does: rcx its aim direction + 0x1f30, r9 + 0x1f40, the vector the function crosses the aim with (U3: the up
 * axis, + 0x11f0 = direction + 0x10 there too), so the U2 aim turns in that frame as well (aim_frame; level: +Y). */
static void u2_aim_camera_input(unsigned char *camera) {
    if (!camera) return;
    float lo, hi;
    aim_limits(-*u2g.aim_lo,*u2g.aim_hi,&lo,&hi);
    aim_input("u2a",&u2_aim,u2_aim_on(),camera,(float *)(camera+0x1f30),u2g.aim_invert,lo,hi,(const float *)(camera+0x1f40),
              &u2_frame,u2_clock_ticks(),u2g.invert);
}
/* A cover camera: flat direction dir (x, 0, z, 0) and pitch in degrees inside lo..hi; follow-camera input
 * (not while aiming), the follow camera's invert options. */
static void cover_input(const char *hook, FrameTurn *frame, int64_t ticks, LookCheck *s, int enabled, unsigned char *camera, float *dir,
                        float *pitch, const int *flags, float lo, float hi) {
    look_camera_ms=now_ms();   /* (a cover camera runs: not a mounted gun, see aim_active; also on its early returns) */
    const float heading=dir_heading(dir), pitch_in=*pitch;
    if (!enabled) {
        s->camera=NULL;
        mouse_trace(hook,camera,1,heading,pitch_in,0.0f,0.0f,'o');
        return;
    }
    const float horizontal=dir[0]*dir[0]+dir[2]*dir[2];
    if (!isfinite(horizontal) || horizontal<0.81f || horizontal>1.21f || !isfinite(*pitch)) {
        s->camera=NULL;
        mouse_trace(hook,camera,1,heading,pitch_in,0.0f,0.0f,'u');
        return;
    }
    float dx=0, dy=0;
    char mode='f';
    const int ready=look_ready(s,camera,atan2f(dir[0],dir[2]),now_ms());
    const int took=ready && frame_take(frame,camera,ticks,&dx,&dy,&mode);
    mouse_trace(hook,camera,1,heading,pitch_in,dx,dy,mode);
    if (!took || (dx==0.0f && dy==0.0f)) return;
    s->taken[0]+=dx;
    s->taken[1]+=dy;
    game_invert(flags,&dx,&dy);
    const float per_count=look_scale();
    if (dx!=0.0f) checked_turn(s,camera,dir,dx,per_count);
    if (dy!=0.0f) {
        float next=*pitch-dy*per_count*look_invert()*57.29578f;
        if (next>hi && next>*pitch) next=*pitch>hi ? *pitch : hi;
        if (next<lo && next<*pitch) next=*pitch<lo ? *pitch : lo;
        if (isfinite(next)) *pitch=next;
    }
}
/* ---- Uncharted 3: the hanging aim camera (issue #36) -------------------------------------------------------------
 * Aiming while hanging from a ledge, a ladder or a wall (and the right button there without a weapon) runs a camera of
 * its own (vtable 1.02 + 0x1670400 / 1.00 + 0x1365660) over the walking camera, which
 * stops; no hook took the mouse there, so it was the right stick ("the pad's aiming sensitivity"). Its update (1.02
 * 0x4d03b0, 1.00 0x1105b0: rdi the output, rsi the camera, rdx the input) passes a copy of its aim direction (camera +
 * 0x200, x y z 0) to the games' shared aim function (1.02 0x9285c0, 1.00 0x317740; the aim camera calls it with + 0x11e0
 * and keeps the result) together with its state (camera + 0x1b0). That function is hooked at its entry for this caller
 * only (the return address): the mouse turns the direction (+ 0x200 and the copy) as the aim cameras do, with the aim
 * sensitivity while aiming, inside +-80 degrees of the plane across the up axis the update passes along (r9: the up axis
 * of its input's orientation, which leans with Drake on the tilted hulk of chapter 12; aim_frame), turned about that
 * axis as the stick is; the stick still adds its own turn. Whether the game keeps the turn
 * shows at the next call (LookCheck: 3 put back and the mouse is the stick for 0.5 s). BB_MOUSELOOK_U3_HANG=0: the
 * stick there (as before). */
KNOB(u3_hang_on,"BB_MOUSELOOK_U3_HANG",1)
static const struct { uint64_t fn, caller_ret, update; } u3_hang_codes[]={
    {0x9285c0,0x4d09d3,0x4d03b0},   /* 1.02 */
    {0x317740,0x110a1c,0x1105b0},   /* 1.00 */
};
static const unsigned char sig_u3_aimfn_102[]={PUSHES5,0x48,0x81,0xec,0xd8,0x00,0x00,0x00,0xc5,0xfa,0x11,0x85};
static const unsigned char sig_u3_aimfn_100[]={PUSHES5,0x48,0x81,0xec,0x28,0x03,0x00,0x00,0xc5,0xfa,0x11,0x85};
static const unsigned char sig_u3_hang_102[]={PUSHES5,0x48,0x81,0xec,0x18,0x02,0x00,0x00,0x48,0x89,0xd3,0x49};
static const unsigned char sig_u3_hang_100[]={PUSHES5,0x48,0x81,0xec,0x98,0x02,0x00,0x00,0x49,0x89,0xd4,0x49};
static int u3_hang_check(int v) {
    const uint64_t call=u3_hang_codes[v].caller_ret-5;
    int32_t rel;
    if (!code_is(u3_hang_codes[v].update,v ? sig_u3_hang_100 : sig_u3_hang_102,24) || call+5>image_size || image[call]!=0xe8) return 0;
    memcpy(&rel,image+call+1,4);
    return (int64_t)call+5+rel==(int64_t)u3_hang_codes[v].fn;
}
static LookCheck u3_hang_look={.name="U3 hanging aim"};
/* up: the up axis the update passes to the aim function (r9; aim_frame). */
static void u3_hang_aim_input(unsigned char *state, float *copy, const float *up) {
    if (!state || !copy) return;
    unsigned char *camera=state-0x1b0;
    float *dir=(float *)(camera+0x200);
    const float heading=dir_heading(dir), pitch=dir_pitch(dir);
    AimFrame frame;
    aim_frame(&frame,up);
    trace_vectors("u3h",camera,dir,up);
    if (look_debug()) {
        static uint64_t last;
        const uint64_t now=now_ms();
        if (now-last>=250) {
            last=now;
            printf("Mouse look debug: U3 hanging aim: direction %.3f %.3f %.3f (world elevation %.1f), up axis %.3f %.3f %.3f "
                   "(leaning %.1f), elevation from it %.1f, aim %d\n",dir[0],dir[1],dir[2],pitch,up ? up[0] : 0.0f,
                   up ? up[1] : 1.0f,up ? up[2] : 0.0f,frame_tilt(&frame),frame_elevation(&frame,dir)*57.29578f,aim_buttons());
            fflush(stdout);
        }
    }
    if (!u3_hang_on()) { mouse_trace("u3h",camera,1,heading,pitch,0.0f,0.0f,'o'); return; }
    aim_hook_seen();
    trace_extra[0]=frame_elevation(&frame,dir)*57.29578f;
    trace_extra[1]=frame_tilt(&frame);
    if (!frame_usable(&frame,dir) || !frame_usable(&frame,copy)) {
        u3_hang_look.camera=NULL;
        mouse_trace("u3h",camera,1,heading,pitch,0.0f,0.0f,'u');
        return;
    }
    if (!look_ready(&u3_hang_look,camera,frame_heading(&frame,dir),now_ms())) {
        mouse_trace("u3h",camera,1,heading,pitch,0.0f,0.0f,'f');
        return;
    }
    const int player=*(const int *)(camera+0xe4);
    const int *flags=player>=0 && player<=3 ? u3_aim_invert_flags(player) : NULL;
    float dx=0, dy=0;
    char mode='-';
    int took;
    if (aim_buttons()) {
        took=take_mouse(&dx,&dy) && (dx!=0.0f || dy!=0.0f);
        if (took) mode='d';
    } else {
        /* (the fade after the release: the walking camera may run in the same frame, so they share one take) */
        took=frame_take(&u3_frame,camera,u3_clock_ticks(),&dx,&dy,&mode) && (dx!=0.0f || dy!=0.0f);
    }
    trace_extra[0]=frame_elevation(&frame,dir)*57.29578f;
    trace_extra[1]=frame_tilt(&frame);
    mouse_trace("u3h",camera,1,heading,pitch,dx,dy,took ? mode : '-');
    if (!took) return;
    u3_hang_look.taken[0]+=dx;
    u3_hang_look.taken[1]+=dy;
    game_invert(flags,&dx,&dy);
    const float per_count=look_scale();
    if (dx!=0.0f) frame_checked_turn(&u3_hang_look,camera,&frame,dir,dx,per_count);
    if (dy!=0.0f) frame_pitch(&frame,dir,dy,per_count,-80.0f,80.0f);
    memcpy(copy,dir,3*sizeof(float));
}
static void u3_cover_camera_input(unsigned char *camera) {
    if (!camera) return;
    const float lo=-*(const float *)(camera+0x21c), hi=*(const float *)(camera+0x218);
    cover_input("u3c",&u3_frame,u3_clock_ticks(),&u3_cover_look,u3_cover_on(),camera,(float *)(camera+0x2f0),(float *)(camera+0x2e0),
                u3_invert_flags(camera),isfinite(lo) && lo<0.0f && lo>-90.0f ? lo : -60.0f,
                isfinite(hi) && hi>0.0f && hi<90.0f ? hi : 60.0f);
}
static void u2_cover_camera_input(unsigned char *camera) {
    if (!camera) return;
    const float *tune=*(const float *const *)(camera+0x1290);
    if (!tune) return;
    const float lo=-tune[0xc/4], hi=tune[0x8/4];
    cover_input("u2c",&u2_frame,u2_clock_ticks(),&u2_cover_look,u2_cover_on(),camera,(float *)(camera+0x1c0),(float *)(camera+0x1b0),
                u2g.invert,isfinite(lo) && lo<0.0f && lo>-90.0f ? lo : -60.0f,
                isfinite(hi) && hi>0.0f && hi<90.0f ? hi : 60.0f);
}

/* ---- Uncharted 1 ------------------------------------------------------------------------------- */
/* (Bilal) The cameras' updates (vtable +0x98, called per camera of the blend) get (rdi) the location they
 * return, (rsi) the camera and (rdx) the params: +0x08 a byte, 1 for the newest camera of the blend (the one
 * the player steers) and 0 for older ones still blending out, +0x10 the pad input, +0x18 the blend
 * progress. The mouse turns the camera's own direction and height before its stick step: no ramp, dead zone
 * or turn-speed cap, the same angle per count as in Uncharted 2 and 3, the vertical step matched to the
 * horizontal one through the stick rates' ratio, with the game's invert options. Whether the game kept a
 * turn shows at the next call (LookCheck). Not the newest camera, an unusable direction or that fallback: no
 * mouse taken, so the pad read makes the mouse the right stick. */
static LookCheck u1_follow={.name="U1 follow"}, u1_cover={.name="U1 cover"};
static int u1_frame(void) {
    const int *clock=*u1g.clock;
    return clock ? clock[2] : -1;
}
/* The cover camera (CameraControlCover) has the same kind of position spring as the follow camera (1.02 0xa4c75: SmoothCD,
 * the shown position + 0x250 and its velocity + 0x260 toward a target round the cover spot + 0x2a0, 20 rad/s): a mouse
 * turn showed ~100 ms late there too. BB_MOUSELOOK_U1_COVER_LAG=1 (default): the cover camera's mouse goes through the
 * follow camera's mouse spring as well (one spring: whichever of the two the player steers) and its turns turn the spring
 * state about the cover spot, so cover feels like walking. Yaw only (the cover pitch keeps the game's spring). 0: as
 * before. */
KNOB(u1_cover_lag_fix,"BB_MOUSELOOK_U1_COVER_LAG",1)
static int u1_cover_lag_on(void) { return u1_cover_lag_fix() && u1_lag_on(); }
static void u1_cover_spring_yaw(unsigned char *camera, float angle) {
    float *f=(float *)camera;
    float *pos=f+0x250/4, *vel=f+0x260/4;
    const float *pivot=f+0x2a0/4;
    for (unsigned i=0;i<3;++i) if (!isfinite(pos[i]) || !isfinite(vel[i]) || !isfinite(pivot[i])) return;
    float r[3]={pos[0]-pivot[0],0.0f,pos[2]-pivot[2]};
    if (r[0]*r[0]+r[2]*r[2]>400.0f) return;
    rotate_xz(r,angle);
    pos[0]=pivot[0]+r[0];
    pos[2]=pivot[2]+r[2];
    rotate_xz(vel,angle);
}
static int u1_take(LookCheck *s, float *dx, float *dy) {
    const int spring=s==&u1_follow || (s==&u1_cover && u1_cover_lag_on());
    if (!(spring ? take_look_u1_follow(dx,dy) : take_look(dx,dy)) || (*dx==0.0f && *dy==0.0f)) return 0;
    s->taken[0]+=*dx;
    s->taken[1]+=*dy;
    game_invert(u1g.invert,dx,dy);
    return 1;
}
/* The follow camera (CameraControlFollow2, the default third-person camera): it looks along camera + 0x1310
 * (x, y, z, 0) and sits at + 0x12bc on its vertical arc (0..1). Its stick step turns the direction about +Y
 * by -stickX * rate * scale(+0x13d0) * frame time degrees, the rate (+0x12c0) ramping from tune[0x58] up to
 * tune[0x5c] deg/s while the stick is held (tune = *(camera + 0x1e0)), and moves along the arc with the arc
 * step (camera, delta), delta = tune[0x6c] * scale(+0x13d4) * frame time * stickY, which keeps it in 0..1. */
typedef ABI float (*U1ArcStep)(void *camera, float delta);
static int u1_follow_usable(const float *dir) {
    const float horizontal=dir[0]*dir[0]+dir[2]*dir[2];
    const float length=horizontal+dir[1]*dir[1];
    return isfinite(length) && length>0.81f && length<1.21f && horizontal>=0.25f;
}
static struct {
    int frame; /* the game's frame counter when it was taken, -1: none */
    const unsigned char *camera;
    float dx, dy, per_count;
} u1_frame_turn={.frame=-1};
static void u1_steer_notes(unsigned char *camera) {
    const float x=u1_steer.x;
    if (x==0.0f || !camera || !u1_steer_enabled()) return;
    const int clock=u1_frame();
    if (clock<0) return;
    *(int *)(camera+0x1348)=clock;
    if (fabsf(x)>0.3f) camera[0x1321]=0;
}
/* The follow camera's position spring (measured 2026-11-14, EU 1.02 jungle, 144 FPS). Its update builds the target
 * position pivot + (dir.x * o.x, o.y, dir.z * o.x) * distance (o = the arc's curve at + 0x12bc, vtable + 0x130;
 * distance + 0x12b4; pivot x/z = + 0x12f0/+ 0x12f8) and moves the camera's shown position (+ 0x1250, velocity
 * + 0x1240) toward it with a critically damped spring of 35..tune[0x74] (20) rad/s; away from the player (the
 * usual case) the view looks from that smoothed position at the pivot. A mouse turn of the direction so showed
 * up through the spring: the shown camera reached half of a turn 90-100 ms after the hook made it (U2 and U3
 * ~65-70 ms, aim cameras ~10 ms), a slow ramp in and tail out. The stick turns slowly enough for the spring not
 * to show; the mouse turns in one frame. So a mouse turn also turns the spring's state about the pivot (and a
 * mouse arc change moves it by the target's change): the view takes the turn in the frame it is made, 1:1, and
 * the spring still smooths everything else (the player's own movement, walls, the game's swings).
 * The turn reaches the spring state through the follow camera's own mouse spring (u1_lag_take): a tuned lag, not none.
 * BB_MOUSELOOK_U1_LAG_FIX=0: the old behaviour (the turn through the game's spring). */
static int u1_lag_on(void) { return u1_enabled() && u1_lag_fix(); }
static int u1_spring_kept(void) { return !u1_lag_on(); }
typedef ABI void *(*U1Curve)(float *out, void *camera, float arc);
typedef ABI float (*U1Height)(void *camera, float arc);
static int u1_spring_usable(const unsigned char *camera) {
    const float *f=(const float *)camera;
    for (unsigned i=0;i<3;++i)
        if (!isfinite(f[0x1250/4+i]) || !isfinite(f[0x1240/4+i]) || !isfinite(f[0x12f0/4+i])) return 0;
    const float rx=f[0x1250/4]-f[0x12f0/4], rz=f[0x1250/4+2]-f[0x12f0/4+2];
    return rx*rx+rz*rz<400.0f;   /* within 20 units: the camera's own state, not a stale one */
}
static void u1_spring_yaw(unsigned char *camera, float angle) {
    if (u1_spring_kept() || !u1_spring_usable(camera)) return;
    float *f=(float *)camera;
    float *pos=f+0x1250/4, *vel=f+0x1240/4;
    const float *pivot=f+0x12f0/4;
    float r[3]={pos[0]-pivot[0],0.0f,pos[2]-pivot[2]};
    rotate_xz(r,angle);
    pos[0]=pivot[0]+r[0];
    pos[2]=pivot[2]+r[2];
    rotate_xz(vel,angle);
}
/* The arc's curve point (o.x horizontal, o.y height), the game's own function (the arc step calls it too). */
/* The follow camera's own function in a vtable slot, or 0 (another camera class: nothing is called). */
static uintptr_t u1_follow_fn(const unsigned char *camera, unsigned slot, uint64_t expected) {
    const uintptr_t *vt=*(const uintptr_t *const *)camera;
    const uintptr_t fn=vt ? vt[slot/8] : 0;
    return expected && fn==(uintptr_t)(image+expected) ? fn : 0;
}
static int u1_curve(unsigned char *camera, float arc, float *out) {
    const uintptr_t fn=u1_follow_fn(camera,0x130,u1->curve);
    if (!fn) return 0;
    _Alignas(16) float o[4];
    ((U1Curve)fn)(o,camera,arc);
    out[0]=o[0];
    out[1]=o[1];
    return isfinite(o[0]) && isfinite(o[1]);
}
static void u1_spring_arc(unsigned char *camera, const float *dir, float arc_before, float arc_after) {
    if (u1_spring_kept() || arc_before==arc_after || !u1_spring_usable(camera)) return;
    float a[2], b[2];
    if (!u1_curve(camera,arc_before,a) || !u1_curve(camera,arc_after,b)) return;
    float *f=(float *)camera;
    const float distance=f[0x12b4/4];   /* a scale of the curve (1 = the setting's distance; walls pull it in) */
    if (!isfinite(distance) || distance<=0.0f || distance>20.0f) return;
    f[0x1250/4]+=dir[0]*(b[0]-a[0])*distance;
    f[0x1250/4+1]+=(b[1]-a[1])*distance;
    f[0x1250/4+2]+=dir[2]*(b[0]-a[0])*distance;
    /* The look-at height over the pivot (+ 0x12e0, velocity + 0x12e4) follows the arc's height (vtable + 0x128,
     * a plain lerp of + 0x1278 / + 0x1290 / + 0x12a4 by the arc) through a spring of tune[0x74] rad/s too. */
    const uintptr_t fn=u1_follow_fn(camera,0x128,u1->height);
    if (!fn || !isfinite(f[0x12e0/4])) return;
    const float h0=((U1Height)fn)(camera,arc_before), h1=((U1Height)fn)(camera,arc_after);
    if (isfinite(h0) && isfinite(h1) && fabsf(h1-h0)<4.0f) f[0x12e0/4]+=h1-h0;
}
static void u1_follow_turn(unsigned char *camera, float *dir, const float *tune, float dx, float dy, float per_count,
                           int newest) {
    if (dx!=0.0f) {
        if (newest) checked_turn(&u1_follow,camera,dir,dx,per_count);
        else rotate_look(dir,dx,per_count);
        u1_spring_yaw(camera,-dx*per_count);
    }
    if (dy!=0.0f) {
        const float *f=(const float *)camera;
        const float yaw_full=tune[0x5c/4]*f[0x13d0/4]*0.017453292f;
        const float arc_full=tune[0x6c/4]*f[0x13d4/4];
        if (yaw_full>1e-4f && arc_full>0.0f && isfinite(yaw_full) && isfinite(arc_full)) {
            const float delta=dy*per_count*look_invert()*runtime_mouse_camera_vertical()*(arc_full/yaw_full);
            const float next=((U1ArcStep)(image+u1->arc))(camera,delta);
            if (isfinite(next) && next>=0.0f && next<=1.0f) {
                const float before=*(float *)(camera+0x12bc);
                *(float *)(camera+0x12bc)=next;
                u1_spring_arc(camera,dir,before,next);
            }
        }
    }
}
/* (Bilal, opt-in BB_MOUSELOOK_U1_STEP=1) The update's hook decides the turn and the stick step's hook
 * applies it, where the stick turns too; a turn the step did not take is applied at the camera's next update. */
static struct {
    unsigned char *camera;
    const float *tune;
    float dx, dy, per_count;
    int newest;
} u1_pending[4];
static void u1_apply_pending(unsigned char *camera) {
    for (unsigned i=0;i<4;++i) {
        if (u1_pending[i].camera!=camera) continue;
        u1_follow_turn(camera,(float *)(camera+0x1310),u1_pending[i].tune,u1_pending[i].dx,u1_pending[i].dy,
                       u1_pending[i].per_count,u1_pending[i].newest);
        u1_pending[i].camera=NULL;
    }
}
static void u1_queue_turn(unsigned char *camera, const float *tune, float dx, float dy, float per_count, int newest) {
    if (!u1_step_enabled()) {
        u1_follow_turn(camera,(float *)(camera+0x1310),tune,dx,dy,per_count,newest);
        return;
    }
    unsigned slot=0;
    for (unsigned i=0;i<4;++i)
        if (u1_pending[i].camera==camera || !u1_pending[i].camera) { slot=i; break; }
    if (u1_pending[slot].camera && u1_pending[slot].camera!=camera) u1_apply_pending(u1_pending[slot].camera);
    u1_pending[slot].camera=camera;
    u1_pending[slot].tune=tune;
    u1_pending[slot].dx=dx;
    u1_pending[slot].dy=dy;
    u1_pending[slot].per_count=per_count;
    u1_pending[slot].newest=newest;
}
/* (Bilal) The stick step returns whether the player steers (stick not 0); the update hands that to the wall
 * push step, which does nothing while the player steers and otherwise turns the camera away from a wall
 * (measured: 2..3.5 degrees a frame against the mouse at a doorway). The patch after the step's call
 * (runtime_mouselook_install_patches) ORs mouse_steering in. */
static void u1_step_input(unsigned char *camera) {
    if (camera) u1_apply_pending(camera);
    mouse_steering=u1_steer_enabled() && steering_now(&u1_steer);
}
static void u1_follow_debug(const unsigned char *camera, const unsigned char *params) {
    static uint64_t last;
    static float last_heading;
    static unsigned calls, top;
    ++calls;
    if (!params || !params[0x08]) return;
    ++top;
    const uint64_t now=now_ms();
    if (now-last<1000 || !camera) return;
    const float *d=(const float *)(camera+0x1310), *f=(const float *)camera;
    const float heading=atan2f(d[0],d[2])*57.29578f;
    const LookCheck *s=&u1_follow;
    printf("Mouse look debug: U1 follow %u calls (%u newest), heading %.1f, turned %.1f, arc %.3f, rate %.0f, mouse %s, "
           "turns %u kept %u dropped %u fallbacks %u, counts %.0f %.0f\n",
           calls,top,heading,last ? wrap_angle((heading-last_heading)*0.017453292f)*57.29578f : 0.0f,f[0x12bc/4],
           f[0x12c0/4],now<s->stick_until ? "stick (fallback)" : "direct",s->turns,s->kept,s->dropped,s->fallbacks,
           s->taken[0],s->taken[1]);
    fflush(stdout);
    last=now;
    last_heading=heading;
    calls=top=0;
}
/* BB_MOUSE_TRACE: "<s> u1s <dir heading> <shown heading> | pos .. pivot .. | far <s> height <+0x12e0>" for the newest
 * follow camera at its update's entry (last frame's state): the shown heading is the pivot seen from the smoothed
 * position (u1_spring_yaw), which the shown camera matched within 0.1 degrees (BB_CAMERA_LOG). */
static void u1_spring_trace(const unsigned char *camera) {
    if (!trace_file || !camera) return;
    const float *f=(const float *)camera;
    const float *pos=f+0x1250/4, *pivot=f+0x12f0/4;
    pthread_mutex_lock(&trace_lock);
    fprintf(trace_file,"%.4f u1s %.3f %.3f | pos %.3f %.3f %.3f pivot %.3f %.3f %.3f | far %.2f height %.3f\n",trace_seconds(),
            dir_heading(f+0x1310/4),atan2f(pivot[0]-pos[0],pivot[2]-pos[2])*57.29578f,pos[0],pos[1],pos[2],pivot[0],pivot[1],
            pivot[2],1.0f-f[0x144c/4],f[0x12e0/4]);
    pthread_mutex_unlock(&trace_lock);
}
static int u1_aim_share(unsigned char *camera, float *dir, const float *tune, int usable);   /* (below, with the aim) */
static void u1_release_follow_turn(float dx, float per_count);
static void u1_follow_camera_input(unsigned char *camera, unsigned char *params) {
    if (look_debug()) u1_follow_debug(camera,params);
    if (params && params[0x08]) u1_spring_trace(camera);
    if (!u1_enabled() || !camera || !params) return;
    u1_apply_pending(camera); /* a turn its last stick step did not take */
    float *dir=(float *)(camera+0x1310);
    const float *tune=*(const float *const *)(camera+0x1e0);
    const int usable=tune && u1_follow_usable(dir);
    const float heading=dir_heading(dir), arc=*(const float *)(camera+0x12bc);
    if (u1_aim_share(camera,dir,tune,usable)) return;   /* aiming: the follow camera under the aim takes the aim's turn */
    if (!params[0x08]) {
        /* An older camera still blending out: the newest camera's turn of this frame (the stick turns every
         * camera of the blend, so the view does not jump back when the game returns to this one). */
        if (usable && u1_frame_turn.frame==u1_frame() && u1_frame_turn.camera!=camera) {
            u1_queue_turn(camera,tune,u1_frame_turn.dx,u1_frame_turn.dy,u1_frame_turn.per_count,0);
            u1_steer_notes(camera);
            mouse_trace("u1f",camera,0,heading,arc,u1_frame_turn.dx,u1_frame_turn.dy,'s');
        } else {
            mouse_trace("u1f",camera,0,heading,arc,0.0f,0.0f,'-');
        }
        return;
    }
    u1_frame_turn.frame=-1;
    if (!usable) {
        u1_follow.camera=NULL;
        mouse_trace("u1f",camera,1,heading,arc,0.0f,0.0f,'u');
        return;
    }
    float dx=0, dy=0;
    const float per_count=look_scale();
    const float yaw_full=tune[0x5c/4]**(const float *)(camera+0x13d0)*0.017453292f;
    const float frame_time=*u1g.frame_time;
    /* A turn the game put back (LookCheck): its spring turn goes back too, or the view would show the turn and then
     * drift back with the spring while the direction already is where it was. */
    const unsigned dropped=u1_follow.dropped;
    const int checked=u1_follow.camera==camera;
    const float put_back=wrap_angle(u1_follow.before-u1_follow.after);
    const int ready=look_ready_check(&u1_follow,camera,atan2f(dir[0],dir[2]),now_ms());
    if (checked && u1_follow.dropped!=dropped) u1_spring_yaw(camera,put_back);
    if (!ready) {
        steer_update(&u1_steer,0.0f,per_count,frame_time,yaw_full);
        mouse_trace("u1f",camera,1,heading,arc,0.0f,0.0f,'f');
        return;
    }
    const int took=u1_take(&u1_follow,&dx,&dy);
    steer_update(&u1_steer,took ? dx : 0.0f,per_count,frame_time,yaw_full);
    u1_steer_notes(camera);
    {
        const float *input=*(const float *const *)(params+0x10);
        trace_extra[0]=input ? input[2] : 0.0f; /* the right stick X the step will read */
    }
    trace_extra[1]=*(const float *)(camera+0x12c0);
    if (!took) {
        mouse_trace("u1f",camera,1,heading,arc,dx,dy,'-');
        return;
    }
    mouse_trace("u1f",camera,1,heading,arc,dx,dy,'d');
    u1_queue_turn(camera,tune,dx,dy,per_count,1);
    u1_release_follow_turn(dx,per_count);
    u1_frame_turn.frame=u1_frame();
    u1_frame_turn.camera=camera;
    u1_frame_turn.dx=dx;
    u1_frame_turn.dy=dy;
    u1_frame_turn.per_count=per_count;
}
/* (Bilal, near walls) After its stick step the follow camera's update reads the right stick X again (the
 * invert option applied), for a wall timer (|x| >= 0.7 held) and to pull the camera in front of a wall at
 * once (|x| > 0.2). Those two calls go here: the stick X or, when larger, the deflection that turns as fast
 * as the mouse; the stick step itself and every other reader keep the plain stick. */
static ABI float u1_stick_x_read(const float *input) {
    float x=input ? input[2] : 0.0f;
    if (*u1g.invert) x=-x;
    const float phantom=u1_steer.x;
    if (phantom!=0.0f && now_ms()-u1_steer.at<100 && fabsf(phantom)>fabsf(x)) x=phantom;
    return x;
}
/* (Bilal) The cover camera (CameraControlCover): active while camera + 0x1f4 is set; tune = *(camera +
 * 0x1300). Its stick step turns the flat direction camera + 0x240 (x, 0, z, 0) about +Y by -stickX *
 * rate(+0x270, ramping tune[0x1c]..tune[0x20] deg/s) * frame time once the frame counter passes camera +
 * 0x1e4, and lowers the pitch + 0x230 (degrees) by tune[0x30] * frame time * stickY, kept inside
 * -tune[0xc]..tune[8]. */
/* Cover entry and exit blend the cover camera with the follow camera (U1 #10: the stick turns both; only the newest
 * camera turned with the mouse, so the other one of the blend lagged for the blend's time). BB_MOUSELOOK_U1_COVER_SHARE=1
 * (opt-in): the cover camera's turn of a frame also goes to the follow camera blending under it (u1_frame_turn, as the
 * follow camera already shares its own with older follow cameras), and a cover camera that is not the newest gets the
 * follow camera's turn of the frame (OFF by default: not measured, no scripted cover spot). 0: as before. */
KNOB(u1_cover_share_on,"BB_MOUSELOOK_U1_COVER_SHARE",0)
static void u1_cover_camera_input(unsigned char *camera, unsigned char *params) {
    if (!camera || !params || !camera[0x1f4]) return;
    float *dir=(float *)(camera+0x240);
    const float *tune=*(const float *const *)(camera+0x1300);
    const uint64_t now=now_ms();
    const float heading=dir_heading(dir), pitch_in=*(const float *)(camera+0x230);
    if (u1_cover_enabled() && u1_cover_share_on() && !params[0x08] && tune && u1_frame_turn.frame==u1_frame() &&
        u1_frame_turn.camera!=camera && u1_frame_turn.dx!=0.0f) {
        /* an older cover camera of the blend: the newest camera's yaw turn of this frame */
        const float horizontal=dir[0]*dir[0]+dir[2]*dir[2];
        if (isfinite(horizontal) && horizontal>0.81f && horizontal<1.21f) rotate_look(dir,u1_frame_turn.dx,u1_frame_turn.per_count);
        mouse_trace("u1c",camera,0,heading,pitch_in,u1_frame_turn.dx,0.0f,'s');
        return;
    }
    if (!u1_cover_enabled() || !params[0x08] || !tune) {
        mouse_trace("u1c",camera,params[0x08],heading,pitch_in,0.0f,0.0f,'o');
        return;
    }
    const float horizontal=dir[0]*dir[0]+dir[2]*dir[2];
    if (!isfinite(horizontal) || horizontal<0.81f || horizontal>1.21f) {
        u1_cover.camera=NULL;
        mouse_trace("u1c",camera,1,heading,pitch_in,0.0f,0.0f,'u');
        return;
    }
    float dx=0, dy=0;
    if (!look_ready_check(&u1_cover,camera,atan2f(dir[0],dir[2]),now)) {
        mouse_trace("u1c",camera,1,heading,pitch_in,0.0f,0.0f,'f');
        return;
    }
    if (!u1_take(&u1_cover,&dx,&dy)) {
        mouse_trace("u1c",camera,1,heading,pitch_in,0.0f,0.0f,'-');
        return;
    }
    /* Still entering cover (the game ignores the stick then): the movement is dropped. */
    const int *clock=*u1g.clock;
    if (clock && clock[2]<=*(const int *)(camera+0x1e4)) {
        mouse_trace("u1c",camera,1,heading,pitch_in,dx,dy,'e');
        return;
    }
    mouse_trace("u1c",camera,1,heading,pitch_in,dx,dy,'d');
    const float per_count=look_scale();
    if (u1_cover_share_on()) {   /* (the follow camera blending under it gets this turn: u1_follow_camera_input, not newest) */
        u1_frame_turn.frame=u1_frame();
        u1_frame_turn.camera=camera;
        u1_frame_turn.dx=dx;
        u1_frame_turn.dy=dy;
        u1_frame_turn.per_count=per_count;
    }
    if (dx!=0.0f) {
        checked_turn(&u1_cover,camera,dir,dx,per_count);
        if (u1_cover_lag_on()) u1_cover_spring_yaw(camera,-dx*per_count);
    }
    const float yaw_full=tune[0x20/4]*0.017453292f, pitch_full=tune[0x30/4];
    if (dy!=0.0f && yaw_full>1e-4f && pitch_full>0.0f && isfinite(yaw_full) && isfinite(pitch_full)) {
        float *pitch=(float *)(camera+0x230);
        float next=*pitch-dy*per_count*look_invert()*runtime_mouse_camera_vertical()*(pitch_full/yaw_full);
        if (next<-tune[0xc/4]) next=-tune[0xc/4];
        if (next>tune[0x8/4]) next=tune[0x8/4];
        if (isfinite(next)) *pitch=next;
    }
}
/* (Bilal) The jeep's mounted gun (CameraControlRailVehicle, upstream #250): its update calls the look step
 * (camera, look, pad input): look + 4 the yaw and + 8 the pitch (radians), each turned by -stick * rate * the
 * game's camera speed past a dead zone (right x: rate tune[0x20]; right y: tune[0x1c]; tune = *(camera +
 * 0x1e8 + facing * 8), facing camera + 0x204), with their own invert options, then kept inside the game's
 * limits. The mouse turns the yaw and pitch at the step's entry; the game's limits still apply after it.
 * (Not verified in game by Bilal; BB_MOUSELOOK_U1_RAIL=0: the stick there again.) */
static FrameTurn u1_rail_frame;
static void u1_rail_look_input(unsigned char *camera, unsigned char *look) {
    if (!camera || !look) return;
    float *yaw=(float *)(look+4), *pitch=(float *)(look+8);
    const unsigned facing=*(const unsigned *)(camera+0x204);
    const float *tune=facing<4 ? *(const float *const *)(camera+0x1e8+facing*8) : NULL;
    const float heading=*yaw*57.29578f, pitch_in=*pitch*57.29578f;
    if (!u1_rail_enabled() || !tune) {
        mouse_trace("u1r",camera,1,heading,pitch_in,0.0f,0.0f,'o');
        return;
    }
    if (!isfinite(*yaw) || !isfinite(*pitch) || fabsf(*yaw)>7.0f || fabsf(*pitch)>3.2f) {
        mouse_trace("u1r",camera,1,heading,pitch_in,0.0f,0.0f,'u');
        return;
    }
    float dx=0, dy=0;
    char mode='-';
    const int took=frame_take(&u1_rail_frame,camera,u1_frame(),&dx,&dy,&mode);
    mouse_trace("u1r",camera,1,heading,pitch_in,dx,dy,mode);
    if (!took || (dx==0.0f && dy==0.0f)) return;
    game_invert(u1g.rail_invert,&dx,&dy);
    const float per_count=look_scale();
    const float yaw_rate=tune[0x20/4], pitch_rate=tune[0x1c/4];
    const float ratio=isfinite(yaw_rate) && isfinite(pitch_rate) && yaw_rate>1e-3f && pitch_rate>0.0f ? pitch_rate/yaw_rate : 1.0f;
    if (dx!=0.0f) *yaw-=dx*per_count;
    if (dy!=0.0f) *pitch-=dy*per_count*look_invert()*ratio;
}
/* (Bilal) Direct mouse aim in Uncharted 1. The aim camera's update calls the aim function with the controller
 * (rsi) and the camera's remembered aim direction (x, y, z; rcx, the 4th argument). The function turns that
 * direction by the right stick, the camera keeps it, and aim assist and recoil go on top of the shown
 * direction. The mouse turns the remembered direction before the function runs, pitch inside +-70 degrees.
 * The game makes new aim cameras during one press (after a roll, about every 100 ms while Drake gets up; two
 * can take turns within a frame), and each has its own direction: the press's mouse turn is summed, and each
 * controller remembers how much of it it already has, so every camera gets each turn once. A new controller
 * that starts where the last turned direction ended (within 3 degrees) already has the turns; one that
 * starts elsewhere (the game's own direction after a roll) gets them on top. */
static LookCheck u1_aim={.name="U1 aim"};
/* While the zoom camera blends in (~0.5 s from the aim's start) the game puts the remembered direction back to the one
 * it had before our last turn at about every other call (measured 2026-11-22, h2 hand trace, EU 1.02: in the first
 * 0.5 s after the press 52% of the turns were put back exactly, after 0.6 s none; the game's own small changes of the
 * direction, aim assist and the like, happen all the time and are not that). The bookkeeping above had marked those
 * turns as given, so they were lost: the crosshair lagged a quick move, and the next new controller (it starts elsewhere)
 * got the whole press's turn at once, a jump. BB_MOUSELOOK_U1_AIM_REBUILD=1 (off by default, with AIM_START): each controller remembers the
 * direction before and after its last turn and the counts of that turn; a call that finds the direction back where it
 * was before the turn (within a fifth of the turn) gets those counts again. Nothing else changes. 0: the old
 * bookkeeping. (h1's rule, "any change of 0.05 degrees = made anew, give the whole press again", fired on the game's
 * own small changes and made the aim flick: gone.) */
KNOB(u1_aim_rebuild_fix,"BB_MOUSELOOK_U1_AIM_REBUILD",1)
static int u1_aim_rebuild_on(void) { return u1_aim_rebuild_fix(); }
static float dir_angle(const float *a, const float *b);
#define U1_AIM_SAME 0.9999985f   /* cos 0.1 degrees: the same direction */
/* The direction is back where it was before the last turn (entry e, before b, after a). */
static int u1_aim_put_back(const float *e, const float *b, const float *a) {
    const float turn=dir_angle(b,a);
    return turn>0.0003f && dir_angle(e,b)<0.2f*turn && dir_angle(e,a)>0.8f*turn;
}
static struct {
    int held;
    float dx, dy;
    unsigned clock;
    struct {
        const unsigned char *controller;
        float dx, dy;
        unsigned used;
        float left[3];   /* the direction it was left with */
        float before[3]; /* the direction before its last turn */
        float gx, gy;    /* that turn's counts */
    } given[4];
    float last[3];
    int have_last;
    float base[3];       /* the direction the game puts a controller back to during the blend-in (the press's start) */
    int have_base;
    unsigned rebuilt;    /* calls that found the direction made anew (trace / debug) */
} u1_press;
static float dir_cos(const float *a, const float *b) {
    const float dot=a[0]*b[0]+a[1]*b[1]+a[2]*b[2];
    const float l=sqrtf((a[0]*a[0]+a[1]*a[1]+a[2]*a[2])*(b[0]*b[0]+b[1]*b[1]+b[2]*b[2]));
    return l>0.0f ? dot/l : 1.0f;
}
static float dir_angle(const float *a, const float *b) {
    const float c=dir_cos(a,b);
    return acosf(c>1.0f ? 1.0f : c<-1.0f ? -1.0f : c);
}
/* The aim's blend-out (~1 s after the release): the picture is w x the follow camera + (1 - w) x the zoom camera, and
 * the zoom camera no longer turned (u1_aim_input stops at the release) while the follow camera has the mouse: a turn
 * right after a release showed damped. BB_MOUSELOOK_U1_AIM_RELEASE=1 (default): for 1.2 s after the release every aim
 * controller still running also gets the follow camera's turns since the release (yaw, each controller what it does not
 * have yet), so both cameras of the blend show the same turn. 0: as before. */
KNOB(u1_aim_release_on,"BB_MOUSELOOK_U1_AIM_RELEASE",1)
static struct {
    uint64_t until_us;    /* the window's end, 0: none */
    unsigned id;          /* counts the releases */
    float dx;             /* the follow camera's yaw turn since the release (counts, inverted, at per_count) */
    float per_count;
    struct { const unsigned char *controller; unsigned id; float dx; } given[4];
} u1_release;
/* (u1_follow_camera_input, the newest follow camera's take) */
static void u1_release_follow_turn(float dx, float per_count) {
    if (!u1_release.until_us || now_us()>=u1_release.until_us) return;
    u1_release.dx+=dx*per_count;   /* (radians: per_count may differ from the aim's) */
    u1_release.per_count=per_count;
}
static void u1_release_aim(const unsigned char *controller, float *dir) {
    if (!u1_aim_release_on() || !u1_release.until_us || now_us()>=u1_release.until_us || !aim_usable(dir)) return;
    int slot=-1;
    for (int i=0;i<4 && slot<0;++i) if (u1_release.given[i].controller==controller && u1_release.given[i].id==u1_release.id) slot=i;
    if (slot<0) {
        for (int i=0;i<4 && slot<0;++i) if (u1_release.given[i].id!=u1_release.id) slot=i;
        if (slot<0) return;
        u1_release.given[slot].controller=controller;
        u1_release.given[slot].id=u1_release.id;
        u1_release.given[slot].dx=0.0f;
    }
    const float turn=u1_release.dx-u1_release.given[slot].dx;
    u1_release.given[slot].dx=u1_release.dx;
    if (turn!=0.0f) rotate_xz(dir,-turn);
}
static unsigned u1_press_id;   /* counts the presses (u1_aim_input resets u1_press; u1_aim_share) */
static void u1_aim_input(unsigned char *controller, float *dir) {
    if (!u1_aim_on() || !controller || !dir) return;
    aim_hook_seen();
    if (!aim_buttons()) {
        if (u1_press.held && u1_aim_release_on()) {   /* the release: the blend-out window opens */
            u1_release.until_us=now_us()+1200000;
            ++u1_release.id;
            u1_release.dx=0.0f;
        }
        u1_press.held=0;
        u1_release_aim(controller,dir);
        return;
    }
    u1_release.until_us=0;
    bbgpu_note_aiming();
    if (!u1_press.held) {
        memset(&u1_press,0,sizeof(u1_press));
        u1_press.held=1;
        ++u1_press_id;
    }
    if (!aim_usable(dir)) return;
    float dx=0, dy=0;
    const float heading=dir_heading(dir), pitch=dir_pitch(dir);
    if (aim_take(&u1_aim,u1g.invert,&dx,&dy)) {
        u1_press.dx+=dx;
        u1_press.dy+=dy;
    }
    int slot=0, found=0;
    for (int i=0;i<4;++i) {
        if (u1_press.given[i].controller==controller) { slot=i; found=1; break; }
        if (u1_press.given[i].used<u1_press.given[slot].used) slot=i;
    }
    char mode=dx!=0.0f || dy!=0.0f ? 'd' : '-';
    if (!found) {
        const float *l=u1_press.last;
        const int continues=u1_press.have_last && dir_cos(dir,l)>0.9986f;
        u1_press.given[slot].controller=controller;
        u1_press.given[slot].dx=continues ? u1_press.dx : 0.0f;
        u1_press.given[slot].dy=continues ? u1_press.dy : 0.0f;
    } else if (u1_aim_rebuild_fix() && dir_cos(dir,u1_press.given[slot].left)<U1_AIM_SAME) {
        /* The game changed this controller's direction since we left it (2026-11-22 h3/h4 hand traces: up to three
         * controllers per press, two zoom instances and the aim camera that stays after the blend-in):
         *  - set to the direction another controller was just left with: it has every turn of the press;
         *  - put back to where it was before our last turn (the blend-in, every frame): that turn again;
         *  - set back to the press's starting direction (the blend-in's own one, which the lasting controller gets at
         *    its end): none of the press's turns, all of them again;
         *  - anything else (aim assist, small changes): kept as it is, as before. */
        if (u1_press.have_last && dir_cos(dir,u1_press.last)>=U1_AIM_SAME) {
            u1_press.given[slot].dx=u1_press.dx;
            u1_press.given[slot].dy=u1_press.dy;
            if (mode=='-') mode='c';
        } else if (u1_aim_put_back(dir,u1_press.given[slot].before,u1_press.given[slot].left)) {
            u1_press.given[slot].dx-=u1_press.given[slot].gx;
            u1_press.given[slot].dy-=u1_press.given[slot].gy;
            memcpy(u1_press.base,dir,sizeof(u1_press.base));
            u1_press.have_base=1;
            ++u1_press.rebuilt;
            if (mode=='-') mode='b';
        } else if (u1_press.have_base && dir_cos(dir,u1_press.base)>=U1_AIM_SAME) {
            u1_press.given[slot].dx=u1_press.given[slot].dy=0.0f;
            if (mode=='-') mode='0';
        }
    }
    u1_press.given[slot].used=++u1_press.clock;
    const float turn_x=u1_press.dx-u1_press.given[slot].dx, turn_y=u1_press.dy-u1_press.given[slot].dy;
    memcpy(u1_press.given[slot].before,dir,sizeof(u1_press.given[slot].before));
    u1_press.given[slot].gx=turn_x;
    u1_press.given[slot].gy=turn_y;
    const float per_count=look_scale();
    if (turn_x!=0.0f) rotate_look(dir,turn_x,per_count);
    if (turn_y!=0.0f) pitch_dir(dir,turn_y,per_count,-70.0f,70.0f);
    u1_press.given[slot].dx=u1_press.dx;
    u1_press.given[slot].dy=u1_press.dy;
    memcpy(u1_press.given[slot].left,dir,sizeof(u1_press.given[slot].left));
    memcpy(u1_press.last,dir,sizeof(u1_press.last));
    u1_press.have_last=1;
    trace_extra[0]=dir_heading(dir);   /* (trace: the heading it leaves, and the press total's yaw part given now) */
    trace_extra[1]=turn_x;
    mouse_trace("u1a",controller,1,heading,pitch,dx,dy,mode);
}
/* The aim blends in over ~0.5 s and out over ~1 s: the picture is w x the aim (zoom) camera + (1 - w) x the cameras under
 * it, the follow camera among them, and that one did not turn while aiming (take_look: the aim cameras have the mouse).
 * A quick move right after the press so showed only w of itself, and the rest came as w reached 1: a jump (2026-11-22
 * h3 hand trace; the counts themselves were all taken). BB_MOUSELOOK_U1_AIM_SHARE=1 (off by default: measured, the picture
 * during the blend-in is not the follow camera, no change): while aiming, each
 * follow camera gets the aim's turn too (the press's turn total, each camera what it does not have yet: exact, any
 * order of calls; the aim's angle per count, the follow camera's own arc for up and down), so every camera of the
 * blend shows the same turn and the follow camera is already there when the aim ends. 0: the follow camera keeps still
 * while aiming (as before). */
KNOB(u1_aim_share_on,"BB_MOUSELOOK_U1_AIM_SHARE",0)
static int u1_aim_share_enabled(void) { return u1_aim_share_on(); }
static struct { const unsigned char *camera; unsigned press; float dx, dy; } u1_share[4];
static int u1_aim_share(unsigned char *camera, float *dir, const float *tune, int usable) {
    if (!u1_aim_share_on() || !u1_aim_on() || !u1_press.held || !aiming()) return 0;
    int slot=-1, found=0;
    for (int i=0;i<4 && slot<0;++i) if (u1_share[i].camera==camera && u1_share[i].press==u1_press_id) { slot=i; found=1; }
    for (int i=0;i<4 && slot<0;++i) if (u1_share[i].press!=u1_press_id) slot=i;
    if (slot<0) slot=(int)(u1_press_id%4u);
    if (!found) {
        /* (a follow camera that first shows up in the middle of the press was made from the view: it has the turns so far) */
        int started=0;
        for (int i=0;i<4;++i) started|=u1_share[i].press==u1_press_id && i!=slot;
        u1_share[slot].camera=camera; u1_share[slot].press=u1_press_id;
        u1_share[slot].dx=started ? u1_press.dx : 0.0f;
        u1_share[slot].dy=started ? u1_press.dy : 0.0f;
    }
    const float tx=u1_press.dx-u1_share[slot].dx, ty=u1_press.dy-u1_share[slot].dy;
    u1_share[slot].dx=u1_press.dx;
    u1_share[slot].dy=u1_press.dy;
    if (usable && (tx!=0.0f || ty!=0.0f)) u1_follow_turn(camera,dir,tune,tx,ty,look_scale(),0);
    mouse_trace("u1f",camera,0,dir_heading(dir),*(const float *)(camera+0x12bc),tx,ty,'a');
    return 1;
}

/* ---- Uncharted 1: the zoom camera's blend-in (the aim start) ----------------------------------------------------
 * The zoom (aim) camera's update (1.02 0xc43b0, 1.00 0xc42c0: rdi the output, rsi the camera, rdx its stack entry's input,
 * + 0x1c the entry's blend weight, + 0x08 newest) rebuilds its aim vector (+ 0x1830) at every call while that weight is
 * below 1 and the camera's own flag + 0x1798 is clear (1.02 0xc46df, 1.00 0xc45ef), from its blend constants and not from
 * the vector it had: a mouse turn written into the vector (u1_aim_input) did not add up, and the zoom camera's picture
 * left it out for the ~0.5 s of the blend-in; it all showed in one frame when the weight reached 1 (16-48 degrees,
 * measured 2026-11-22). Pads turn slowly and it does not show; 0.3.6.66 dropped those mouse counts instead (the dead
 * spot). BB_MOUSELOOK_U1_ZOOM, only while the mouse is in use (counts within the last 3 s; a pad keeps the game's path):
 *   1: the update sees its weight as 1 (it takes its after-blend path; the camera manager still blends the picture with
 *      the entry's own weight);
 *   2: the camera's flag + 0x1798 is set (the game's own "no rebuild", set by its init paths): only the rebuild is left
 *      out, every other use of the weight stays;
 *   0 (default until measured): as the game. */
static int u1_zoom_mode(void) {
    static int v=-1;
    if (v<0) { const char *e=getenv("BB_MOUSELOOK_U1_ZOOM"); v=e && *e ? atoi(e) : 1; if (v<0 || v>2) v=1; if (!runtime_mouselook_enabled()) v=0; }
    return v;
}
static const unsigned char sig_u1_zoom[]={PUSHES5,0x48,0x81,0xec,0x68,0x02,0x00,0x00,0x49,0x89,0xd7,0x48};
static void u1_zoom_input(unsigned char *camera, unsigned char *input) {
    const int mode=u1_zoom_mode();
    if (!mode || !camera || !input || !u1_enabled()) return;
    const uint64_t m=mouse_moved_us;
    if (!m || now_us()-m>3000000 || !runtime_pad_aim_held()) return;   /* (the aim's start only: the blend-out keeps its path) */
    float *w=(float *)(input+0x1c);
    if (!(*w<1.0f) || !isfinite(*w)) return;
    const float was=*w;
    if (mode==1) *w=1.0f;
    else camera[0x1798]=1;
    if (trace_file) {
        pthread_mutex_lock(&trace_lock);
        fprintf(trace_file,"%.4f u1z %p mode %d weight %.3f newest %d\n",trace_seconds(),(void *)camera,mode,was,input[0x08]);
        pthread_mutex_unlock(&trace_lock);
    }
}

/* ---- Uncharted 1: the look-around camera (V / d-pad up) ------------------------------------------------------------
 * Its update (1.02 0xb3930, 1.00 0xb3840: rdi the output, rsi the camera, rdx its state: *(state) -> the previous angles,
 * yaw + 0x20 and pitch + 0x24 in degrees, state + 0x10 the pad input) reads the right stick through the follow camera's
 * reader (with the invert option) and turns the previous angles by stick x dt speed (yaw lowered for right, pitch raised
 * for down), the limits after. No hook took the mouse there, so it was the stick (capped speed, the stick's curve). The
 * mouse turns the previous angles at the entry, 1:1 (the follow camera's degrees per count, the game's limits after).
 * BB_MOUSELOOK_U1_LOOK=0: the stick there (as before). */
KNOB(u1_look_on,"BB_MOUSELOOK_U1_LOOK",1)
static const unsigned char sig_u1_look[]={PUSHES5,0x48,0x81,0xec,0x18,0x01,0x00,0x00,0x48,0x89,0xd3,0x49};
static void u1_look_input(unsigned char *camera, unsigned char *state) {
    if (!camera || !state || !u1_enabled()) return;
    float *angles=*(float **)state;
    if (!angles || (uintptr_t)angles<0x10000) return;
    float *yaw=(float *)((unsigned char *)angles+0x20), *pitch=yaw+1;
    if (!u1_look_on()) { mouse_trace("u1v",camera,1,*yaw,*pitch,0.0f,0.0f,'o'); return; }
    if (!isfinite(*yaw) || !isfinite(*pitch) || fabsf(*yaw)>720.0f || fabsf(*pitch)>180.0f) {
        mouse_trace("u1v",camera,1,*yaw,*pitch,0.0f,0.0f,'u');
        return;
    }
    float dx=0, dy=0;
    if (!take_look(&dx,&dy) || (dx==0.0f && dy==0.0f)) { mouse_trace("u1v",camera,1,*yaw,*pitch,0.0f,0.0f,'-'); return; }
    mouse_trace("u1v",camera,1,*yaw,*pitch,dx,dy,'d');
    game_invert(u1g.invert,&dx,&dy);
    const float deg=look_scale()*57.29578f;
    *yaw-=dx*deg;
    *pitch+=dy*deg*look_invert();
}

/* ---- the callbacks ----------------------------------------------------------------------------- */
/* probe.c's thunk: (rdi, rsi, image, r14, regs), regs = the saved rbx r11 r10 r9 r8 rdx rcx rax rflags (the
 * thunk restores them from there: writing regs[5] gives the function another third argument), then the
 * 128-byte red-zone step, then the return address (regs[25]) and the caller's stack arguments. Each
 * callback runs only for the version the game was found to be (runtime_mouselook_prepare). */
#define CB(name) static void MS_ABI name(uint64_t rdi, uint64_t rsi, uint64_t base, uint64_t r14, const uint64_t *regs)
#define UNUSED (void)base; (void)r14
CB(u1_follow_102) { UNUSED; (void)rdi; if (u1==&u1_codes[0]) u1_follow_camera_input((unsigned char *)rsi,(unsigned char *)regs[5]); }
CB(u1_follow_100) { UNUSED; (void)rdi; if (u1==&u1_codes[1]) u1_follow_camera_input((unsigned char *)rsi,(unsigned char *)regs[5]); }
CB(u1_step_102) { UNUSED; (void)rsi; (void)regs; if (u1==&u1_codes[0]) u1_step_input((unsigned char *)rdi); }
CB(u1_step_100) { UNUSED; (void)rsi; (void)regs; if (u1==&u1_codes[1]) u1_step_input((unsigned char *)rdi); }
CB(u1_cover_102) { UNUSED; (void)rdi; if (u1==&u1_codes[0]) u1_cover_camera_input((unsigned char *)rsi,(unsigned char *)regs[5]); }
CB(u1_cover_100) { UNUSED; (void)rdi; if (u1==&u1_codes[1]) u1_cover_camera_input((unsigned char *)rsi,(unsigned char *)regs[5]); }
CB(u1_aim_102) { UNUSED; (void)rdi; if (u1==&u1_codes[0]) u1_aim_input((unsigned char *)rsi,(float *)regs[6]); }
CB(u1_aim_100) { UNUSED; (void)rdi; if (u1==&u1_codes[1]) u1_aim_input((unsigned char *)rsi,(float *)regs[6]); }
CB(u1_rail_102) { UNUSED; (void)regs; if (u1==&u1_codes[0]) u1_rail_look_input((unsigned char *)rdi,(unsigned char *)rsi); }
CB(u1_zoom_102) { UNUSED; (void)rdi; if (u1==&u1_codes[0]) u1_zoom_input((unsigned char *)rsi,(unsigned char *)regs[5]); }
CB(u1_zoom_100) { UNUSED; (void)rdi; if (u1==&u1_codes[1]) u1_zoom_input((unsigned char *)rsi,(unsigned char *)regs[5]); }
CB(u1_look_102) { UNUSED; (void)rdi; if (u1==&u1_codes[0]) u1_look_input((unsigned char *)rsi,(unsigned char *)regs[5]); }
CB(u1_look_100) { UNUSED; (void)rdi; if (u1==&u1_codes[1]) u1_look_input((unsigned char *)rsi,(unsigned char *)regs[5]); }
CB(u1_rail_100) { UNUSED; (void)regs; if (u1==&u1_codes[1]) u1_rail_look_input((unsigned char *)rdi,(unsigned char *)rsi); }
CB(u2_input_102) { UNUSED; if (u2==&u2_codes[0]) u2_camera_input((unsigned char *)rdi,(float *)rsi,(uint64_t *)regs); }
CB(u2_input_100) { UNUSED; if (u2==&u2_codes[1]) u2_camera_input((unsigned char *)rdi,(float *)rsi,(uint64_t *)regs); }
CB(u2_aim_102) { UNUSED; (void)rsi; (void)regs; if (u2==&u2_codes[0]) u2_aim_camera_input((unsigned char *)rdi); }
CB(u2_aim_100) { UNUSED; (void)rsi; (void)regs; if (u2==&u2_codes[1]) u2_aim_camera_input((unsigned char *)rdi); }
CB(u2_cover_102) { UNUSED; (void)rdi; (void)regs; if (u2==&u2_codes[0]) u2_cover_camera_input((unsigned char *)rsi); }
CB(u2_cover_100) { UNUSED; (void)rdi; (void)regs; if (u2==&u2_codes[1]) u2_cover_camera_input((unsigned char *)rsi); }
CB(u3_input_102) { UNUSED; if (u3==&u3_codes[0]) u3_camera_input((unsigned char *)rdi,(float *)rsi,(uint64_t *)regs); }
CB(u3_input_100) { UNUSED; if (u3==&u3_codes[1]) u3_camera_input((unsigned char *)rdi,(float *)rsi,(uint64_t *)regs); }
CB(u3_aim_102) { UNUSED; (void)rsi; (void)regs; if (u3==&u3_codes[0]) u3_aim_camera_input((unsigned char *)rdi); }
CB(u3_aim_100) { UNUSED; (void)rsi; (void)regs; if (u3==&u3_codes[1]) u3_aim_camera_input((unsigned char *)rdi); }
CB(u3_cover_102) { UNUSED; (void)rsi; (void)regs; if (u3==&u3_codes[0]) u3_cover_camera_input((unsigned char *)rdi); }
CB(u3_cover_100) { UNUSED; (void)rsi; (void)regs; if (u3==&u3_codes[1]) u3_cover_camera_input((unsigned char *)rdi); }
/* the shared aim function: only for the hanging camera's call (its return address at regs[25]) */
CB(u3_aimfn_102) { UNUSED; (void)rdi; if (u3==&u3_codes[0] && u3_hang_ok[0] && regs[25]==(uint64_t)(uintptr_t)(image+u3_hang_codes[0].caller_ret))
                       u3_hang_aim_input((unsigned char *)rsi,(float *)regs[6],(const float *)regs[3]); }
CB(u3_aimfn_100) { UNUSED; (void)rdi; if (u3==&u3_codes[1] && u3_hang_ok[1] && regs[25]==(uint64_t)(uintptr_t)(image+u3_hang_codes[1].caller_ret))
                       u3_hang_aim_input((unsigned char *)rsi,(float *)regs[6],(const float *)regs[3]); }
#define SITE(name,at,sig,cb) {name,at,sig,sizeof(sig),6,cb,NULL}
static const RuntimeGuestCallback sites[]={
    SITE("U1 1.02 follow camera (mouse look)",0xaff80,sig_u1_follow,u1_follow_102),
    SITE("U1 1.02 follow camera stick step (mouse look)",0xaac90,sig_u1_step,u1_step_102),
    SITE("U1 1.02 cover camera (mouse look)",0xa4670,sig_u1_cover,u1_cover_102),
    SITE("U1 1.02 aim (mouse look)",0x276a10,sig_u1_aim,u1_aim_102),
    SITE("U1 1.02 jeep gun (mouse look)",0x2a9690,sig_u1_rail,u1_rail_102),
    SITE("U1 1.02 zoom camera blend-in (mouse look)",0xc43b0,sig_u1_zoom,u1_zoom_102),
    SITE("U1 1.02 look-around camera (mouse look)",0xb3930,sig_u1_look,u1_look_102),
    SITE("U1 1.00 follow camera (mouse look)",0xafe90,sig_u1_follow,u1_follow_100),
    SITE("U1 1.00 zoom camera blend-in (mouse look)",0xc42c0,sig_u1_zoom,u1_zoom_100),
    SITE("U1 1.00 look-around camera (mouse look)",0xb3840,sig_u1_look,u1_look_100),
    SITE("U1 1.00 follow camera stick step (mouse look)",0xaaba0,sig_u1_step,u1_step_100),
    SITE("U1 1.00 cover camera (mouse look)",0xa4590,sig_u1_cover,u1_cover_100),
    SITE("U1 1.00 aim (mouse look)",0x2764c0,sig_u1_aim,u1_aim_100),
    SITE("U1 1.00 jeep gun (mouse look)",0x2a90a0,sig_u1_rail,u1_rail_100),
    SITE("U2 1.02 camera input (mouse look)",0x428f40,sig_u2_input_102,u2_input_102),
    SITE("U2 1.02 aim camera (mouse look)",0x450e40,sig_u2_aim_102,u2_aim_102),
    SITE("U2 1.02 cover camera (mouse look)",0x417450,sig_u2_cover_102,u2_cover_102),
    SITE("U2 1.00 camera input (mouse look)",0x16d920,sig_u2_input_100,u2_input_100),
    SITE("U2 1.00 aim camera (mouse look)",0x18c9a0,sig_u2_aim_100,u2_aim_100),
    SITE("U2 1.00 cover camera (mouse look)",0x161070,sig_u2_cover_100,u2_cover_100),
    SITE("U3 1.02 camera input (mouse look)",0x4e42f0,sig_u3_input_102,u3_input_102),
    SITE("U3 1.02 aim camera (mouse look)",0x511370,sig_u3_aim_102,u3_aim_102),
    SITE("U3 1.02 cover camera (mouse look)",0x4cd030,sig_u3_cover_102,u3_cover_102),
    SITE("U3 1.00 camera input (mouse look)",0x11d4e0,sig_u3_input_100,u3_input_100),
    SITE("U3 1.00 aim camera (mouse look)",0x13c230,sig_u3_aim_100,u3_aim_100),
    SITE("U3 1.00 cover camera (mouse look)",0x10e6d0,sig_u3_cover_100,u3_cover_100),
    SITE("U3 1.02 aim function, hanging aim camera (mouse look)",0x9285c0,sig_u3_aimfn_102,u3_aimfn_102),
    SITE("U3 1.00 aim function, hanging aim camera (mouse look)",0x317740,sig_u3_aimfn_100,u3_aimfn_100),
};
const RuntimeGuestCallback *runtime_mouselook_callbacks(size_t *count) {
    /* Nothing when off, or for a game whose version was not found (its sites would do nothing). */
    *count=runtime_mouselook_enabled() && (u1 || u2 || u3) ? sizeof(sites)/sizeof(*sites) : 0;
    return sites;
}

/* ---- the steering patches (Bilal) ---------------------------------------------------------------- */
/* A jump from image + at (length bytes, whole instructions) to code at p; the rest becomes nops. */
static int patch_jump(uint64_t at, unsigned length, const unsigned char *p) {
    const int64_t delta=(int64_t)(uintptr_t)p-(int64_t)(uintptr_t)(image+at+5);
    if (delta<INT32_MIN || delta>INT32_MAX || length<5) return 0;
    const int32_t rel=(int32_t)delta;
    image[at]=0xe9;
    memcpy(image+at+1,&rel,4);
    memset(image+at+5,0x90,length-5);
    return 1;
}
/* "jmp [rip]; dq image + resume" */
static unsigned emit_jump_back(unsigned char *p, uint64_t resume) {
    static const unsigned char jmp[]={0xff,0x25,0x00,0x00,0x00,0x00};
    memcpy(p,jmp,sizeof(jmp));
    const uint64_t target=(uint64_t)(uintptr_t)(image+resume);
    memcpy(p+sizeof(jmp),&target,8);
    return sizeof(jmp)+8;
}
/* Uncharted 2 and 3: the follow camera's update stores the input function's "the player steers" result (al)
 * in the camera (U2 + 0x271, read by its wall rules; U3 + 0x2c1). The store (its original bytes, checked)
 * gets "or al, [mouse_steering]" in front. */
static int patch_store_al(unsigned char *p, uint64_t at, const unsigned char *store, unsigned len) {
    if (!code_is(at,store,len)) return 0;
    unsigned n=0;
    p[n++]=0x51;                  /* push rcx */
    p[n++]=0x48; p[n++]=0xb9;     /* mov rcx, &mouse_steering */
    const uint64_t flag=(uint64_t)(uintptr_t)&mouse_steering;
    memcpy(p+n,&flag,8);
    n+=8;
    p[n++]=0x0a; p[n++]=0x01;     /* or al, [rcx] */
    p[n++]=0x59;                  /* pop rcx */
    memcpy(p+n,store,len);        /* the original store */
    n+=len;
    emit_jump_back(p+n,at+len);
    return patch_jump(at,len,p);
}
/* A call redirect stub: keeps every register the game's stick read keeps (all but rax and xmm0), calls the
 * handler (SysV, rdi as given) and returns its float in xmm0. */
static unsigned build_call_stub(unsigned char *p, void *handler) {
    unsigned n=0;
    static const unsigned char push[]={0x51,0x52,0x56,0x57,0x41,0x50,0x41,0x51,0x41,0x52,0x41,0x53};
    memcpy(p+n,push,sizeof(push)); /* push rcx rdx rsi rdi r8 r9 r10 r11 */
    n+=sizeof(push);
    /* sub rsp, 0xf8 (entry rsp = 8 mod 16, + 8 pushes, + 0xf8 = 0 mod 16 at the call) */
    p[n++]=0x48; p[n++]=0x81; p[n++]=0xec; p[n++]=0xf8; p[n++]=0x00; p[n++]=0x00; p[n++]=0x00;
    for (unsigned r=1;r<16;++r) { /* movdqu [rsp + (r-1)*16], xmm r */
        p[n++]=0xf3;
        if (r>=8) p[n++]=0x44;
        p[n++]=0x0f; p[n++]=0x7f; p[n++]=(unsigned char)(0x84|((r&7)<<3)); p[n++]=0x24;
        const uint32_t off=(r-1)*16;
        memcpy(p+n,&off,4);
        n+=4;
    }
    p[n++]=0x48; p[n++]=0xb8; /* mov rax, handler */
    const uint64_t target=(uint64_t)(uintptr_t)handler;
    memcpy(p+n,&target,8);
    n+=8;
    p[n++]=0xff; p[n++]=0xd0; /* call rax */
    for (unsigned r=1;r<16;++r) { /* movdqu xmm r, [rsp + (r-1)*16] */
        p[n++]=0xf3;
        if (r>=8) p[n++]=0x44;
        p[n++]=0x0f; p[n++]=0x6f; p[n++]=(unsigned char)(0x84|((r&7)<<3)); p[n++]=0x24;
        const uint32_t off=(r-1)*16;
        memcpy(p+n,&off,4);
        n+=4;
    }
    p[n++]=0x48; p[n++]=0x81; p[n++]=0xc4; p[n++]=0xf8; p[n++]=0x00; p[n++]=0x00; p[n++]=0x00;
    static const unsigned char pop[]={0x41,0x5b,0x41,0x5a,0x41,0x59,0x41,0x58,0x5f,0x5e,0x5a,0x59};
    memcpy(p+n,pop,sizeof(pop)); /* pop r11 r10 r9 r8 rdi rsi rdx rcx */
    n+=sizeof(pop);
    p[n++]=0xc3;
    return n;
}
/* Uncharted 1: the two stick reads after the follow camera's stick step (u1_stick_x_read) and the step's
 * "steering" result handed on (movzx edx, al; mov rdi, r13) with mouse_steering ORed in. */
static void install_u1_patches(unsigned char *stub) {
    static const unsigned char after_step[]={0x0f,0xb6,0xd0,0x4c,0x89,0xef};
    const uint64_t at=u1->after_step;
    if (!code_is(u1->read_x,u1->read_x_code,sizeof(u1->read_x_code)) || !code_is(at,after_step,sizeof(after_step))) {
        puts("Mouse look: Uncharted 1 steering patches unavailable (other code)");
        return;
    }
    for (unsigned i=0;i<2;++i) {
        const uint64_t c=u1->read_x_calls[i];
        int32_t rel;
        if (c+5>image_size) return;
        memcpy(&rel,image+c+1,4);
        if (image[c]!=0xe8 || (int64_t)c+5+rel!=(int64_t)u1->read_x) {
            puts("Mouse look: Uncharted 1 steering patches unavailable (other code)");
            return;
        }
        const int64_t delta=(int64_t)(uintptr_t)stub-(int64_t)(uintptr_t)(image+c+5);
        if (delta<INT32_MIN || delta>INT32_MAX) return;
    }
    build_call_stub(stub,(void *)u1_stick_x_read);
    for (unsigned i=0;i<2;++i) {
        const uint64_t c=u1->read_x_calls[i];
        const int32_t rel=(int32_t)((int64_t)(uintptr_t)stub-(int64_t)(uintptr_t)(image+c+5));
        memcpy(image+c+1,&rel,4);
    }
    unsigned char *p=stub+1024;
    unsigned n=0;
    p[n++]=0x0f; p[n++]=0xb6; p[n++]=0xd0; /* movzx edx, al */
    p[n++]=0x50;                           /* push rax */
    p[n++]=0x48; p[n++]=0xb8;              /* mov rax, &mouse_steering */
    const uint64_t flag=(uint64_t)(uintptr_t)&mouse_steering;
    memcpy(p+n,&flag,8);
    n+=8;
    p[n++]=0x0b; p[n++]=0x10;              /* or edx, [rax] */
    p[n++]=0x58;                           /* pop rax */
    p[n++]=0x4c; p[n++]=0x89; p[n++]=0xef; /* mov rdi, r13 */
    emit_jump_back(p+n,at+sizeof(after_step));
    const int steer=patch_jump(at,sizeof(after_step),p);
    printf("Mouse look: Uncharted 1 follow camera sees mouse turns as steering (stick reads %#llx %#llx%s)\n",
           (unsigned long long)u1->read_x_calls[0],(unsigned long long)u1->read_x_calls[1],
           steer ? ", step result" : "; step result patch unavailable");
}
void runtime_mouselook_install_patches(unsigned char *(*alloc)(size_t size)) {
    if (!image || !steer_enabled() || (!u1 && !u2 && !u3)) return;
    if (u1 && !u1_steer_enabled()) return;
    unsigned char *stub=alloc ? alloc(4096) : NULL;
    if (!stub) { puts("Mouse look: steering patches unavailable (no stub memory near the image)"); return; }
    if (u1) install_u1_patches(stub);
    static const unsigned char u3_store[]={0x88,0x83,0xc1,0x02,0x00,0x00};
    if (u2)
        printf("Mouse look: Uncharted 2 follow cameras see mouse turns as steering (%#llx %s)\n",
               (unsigned long long)u2->store,patch_store_al(stub,u2->store,u2->store_code,u2->store_len) ? "patched" : "unavailable");
    if (u3)
        printf("Mouse look: Uncharted 3 follow cameras see mouse turns as steering (%#llx %s)\n",
               (unsigned long long)u3->store,patch_store_al(stub,u3->store,u3_store,sizeof(u3_store)) ? "patched" : "unavailable");
    fflush(stdout);
}
