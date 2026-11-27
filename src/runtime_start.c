/* BB_START_CONTINUE=1 (gpu/shim/bbport_start.cpp, docs/START.md): the title's Continue, the game's own, run on the
 * game's thread from the menu manager's frame hook (runtime_checkpoint.c) once the title is up.
 *
 * Uncharted 2 and 3 load their menus from data (runtime_exit_menu.c): each item has an id, and the menu host's item
 * handler (host, id, index) runs what the item does when it is picked. The main menu's Continue is BUTTON_CONTINUE
 * (0x161522f1); its case checks the save, puts the host's load request 5 (U3 host+0x2980, U2 host+0x27fc) and runs the
 * host's load step (host, 0), which takes the request (case 5: the save load, the host's next state).
 *
 * Direct (the default): that load request and load step, nothing else: no title item is run.
 * BB_START_VIA_TITLE=1 (and when the load step's code does not match): the handler with the title's item
 * BUTTON_TITLE_START (0x2bbbb5c5: the session set-up, the main menu page), then 0.5 s later BUTTON_CONTINUE, as picking
 * them does.
 *
 * The host: Uncharted 3 has one menu host object (1.02 image+0x17bd080), which the game's own calls of the handler
 * pass (lea rdi of it at 1.02 image+0x76da2b, checked); Uncharted 2's host is the menu builder's (runtime_menumouse.c
 * keeps it from the menu data hook, runtime_exit_menu.c). Every address is checked against the game's bytes first. */
#include "runtime.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define TITLE_START 0x2bbbb5c5u
#define CONTINUE_ID 0x161522f1u

uint64_t runtime_menumouse_u2_host_now(void); /* runtime_menumouse.c */
int runtime_savedata_campaign_reads(void);     /* runtime_savedata.c */
int runtime_savedata_has_campaign(int game);   /* runtime_savedata.c: a campaign save of this game exists */

typedef void (__attribute__((sysv_abi)) *MenuHandler)(void *host, uint32_t id, int index);
typedef void (__attribute__((sysv_abi)) *LoadStep)(void *host, int flag);

typedef struct {
    int game, code;
    const char *name;
    uint64_t handler;                 /* the item handler (its first 13 bytes are the exit menu hook's) */
    unsigned char handler_after[13];  /* its bytes after them */
    uint64_t host;                    /* the host object (image offset); 0: the menu builder's (U2) */
    uint64_t host_lea;                /* lea rdi, [rip+..] of the host in one of the game's own handler calls */
    unsigned char host_lea_code[10];
    uint64_t load_step;               /* the host's load step (host, 0) */
    uint32_t request;                 /* the host's load request field */
    unsigned char load_read[8];       /* mov eax, [rbx+request]; dec eax: at load_step+30 */
    /* The Continue case's own check of the save in play: mov rdi, [rip+iface] (the save data interface) at
     * iface_load, and mov rax,[rdi]; mov esi,0x1c8; add rsi,[rip+state]; call [rax+0x40] (GetRestoreTaskSubnode of
     * the game state's save stream) at subnode_call. The globals are read from these instructions. */
    uint64_t iface_load, subnode_call;
    /* lea rdi, [rip+manager] of the title item's SaveManager request (its one-time set-up): the save manager, whose
     * four request slots the game's own 'saving' test reads (status at +0x40, 0x70 apart; busy: 1, 2 or above 5;
     * only while manager+0x1d8 is set; 1.02 image+0x631a60, the menus' save/load items). */
    uint64_t savemgr_lea;
    /* The title's start item and the main menu's Continue, as the handler gets them (U2/U3: the menus' id hashes; U1
     * builds its menus in code: its own small ids), and where handler_after is checked (after the menu hook's bytes). */
    uint32_t title_start, continue_id;
    int after_at;
    /* The menu host's title entry count (0: none): the boot route waits until the title task has entered the menu
     * host (its Enter, U2 1.02 0x5ccce0 / 1.00 0x2a2485 increments host+0x27f8 and resets the host to its title state
     * 4, "wait for the title level, draw black"). A Continue made before that entry was undone by it: the host stayed
     * in state 4 in play, drawing its black full-screen quad over the picture (runs m4, u2c-u2v; the title route's
     * host ends in state 0, u2w). Made after it, the Continue takes the host to its load state as at the title. */
    uint32_t entered;
} ContinueBuild;

#define LOAD_PROLOGUE {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x53,0x48,0x83,0xec,0x78,0x48,0x89,0xfb}
static const unsigned char load_prologue[16]=LOAD_PROLOGUE;

static const ContinueBuild builds[]={
    {3,102,"Uncharted 3 1.02",0x64ce90,{0x48,0x81,0xec,0xe8,0x02,0x00,0x00,0x89,0x95,0x24,0xfd,0xff,0xff},
     0x17bd080,0x76da2b,{0x48,0x8d,0x3d,0x4e,0xf6,0x04,0x01,0x31,0xd2,0xe8},
     0x6526a0,0x2980,{0x8b,0x83,0x80,0x29,0x00,0x00,0xff,0xc8},
     0x650d9d,0x650de7,0x6516c4,TITLE_START,CONTINUE_ID,13,0},
    {2,102,"Uncharted 2 1.02",0x5c8840,{0x48,0x81,0xe4,0xe0,0xff,0xff,0xff,0x48,0x81,0xec,0x40,0x02,0x00},
     0x1136640,0x5eba46,{0},
     0x5ccad0,0x27fc,{0x8b,0x83,0xfc,0x27,0x00,0x00,0xff,0xc8},
     0x5cb0e6,0x5cb0ef,0x5cb5d9,TITLE_START,CONTINUE_ID,13,0x27f8},
    /* Uncharted 1 1.02: the menu host's handler (0x148e80; the exit menu's hook takes its first 20 bytes): case 9 the
     * title's start (the same SaveManager request, 0x149e23), case 0x13 the main menu's Continue (seen picked with
     * BB_EXIT_MENU_IDS=1, run u1ids: the title's cross gives 8 then 9, the first main menu row 0x13; case 10 is New Game /
     * Chapter Select, its load step request 4 asks Yes/No first). The host: the game's own getter at 0x142c30
     * (lea rax, [host]; ret). */
    {1,102,"Uncharted 1 1.02",0x148e80,{0x4c,0x8b,0x25,0xb0,0x1c,0x80,0x00,0x49,0x8b,0x04,0x24,0x48,0x89},
     0xa7f048,0x142c30,{0},
     0x14ad70,0x91c,{0x8b,0x83,0x1c,0x09,0x00,0x00,0xff,0xc8},
     0,0,0x149e23,9,0x13,25,0},
    /* The 1.00 code (EU and US 1.00), found by the same code patterns in the 1.00 images: the same handler cases, host,
     * load step and request fields; the save manager from a lea of it in the handler (U1 and U3 1.00: lea rbx). */
    {3,100,"Uncharted 3 1.00",0x1e54b0,{0x48,0x81,0xec,0x08,0x03,0x00,0x00,0x89,0x95,0xfc,0xfc,0xff,0xff},
     0x1441ac0,0x2714bd,{0},
     0x1e99e0,0x2980,{0x8b,0x83,0x80,0x29,0x00,0x00,0xff,0xc8},
     0,0,0x1e7c3a,TITLE_START,CONTINUE_ID,13,0},
    {2,100,"Uncharted 2 1.00",0x29e980,{0x48,0x81,0xec,0x68,0x01,0x00,0x00,0x89,0x95,0x8c,0xfe,0xff,0xff},
     0xf2e350,0x249766,{0},
     0x2a2250,0x27fc,{0x8b,0x83,0xfc,0x27,0x00,0x00,0xff,0xc8},
     0,0,0x2a0659,TITLE_START,CONTINUE_ID,13,0x27f8},
    {1,100,"Uncharted 1 1.00",0x148a30,{0x4c,0x8b,0x25,0x60,0xde,0x83,0x00,0x49,0x8b,0x04,0x24,0x48,0x89},
     0xabb148,0x1429b0,{0},
     0x14a8b0,0x91c,{0x8b,0x83,0x1c,0x09,0x00,0x00,0xff,0xc8},
     0,0,0x149e04,9,0x13,25,0},
};

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (double)t.tv_sec+(double)t.tv_nsec*1e-9;
}

static int code_at(uint64_t image, uint64_t at, const unsigned char *bytes, size_t n) {
    return !memcmp((const void *)(uintptr_t)(image+at),bytes,n);
}

/* bbport_start.cpp: the direct load gave no play in time: the title's items next (the fallback). */
static int title_route;
static int step;          /* 0: the start item next, 1: the load next (0.5 s after it), 2: made */
static double step_at;
void runtime_start_use_title_route(void) { title_route=1; step=0; }

static const ContinueBuild *find_build(int game, int code) {
    for (size_t i=0;i<sizeof(builds)/sizeof(builds[0]);++i) if (builds[i].game==game && builds[i].code==code) return &builds[i];
    return NULL;
}

static int32_t rel32(uint64_t image, uint64_t at) { int32_t v; memcpy(&v,(const void *)(uintptr_t)(image+at),4); return v; }

/* The target (image offset) of a lea r64, [rip+rel32] at `at`, 0 when there is none. */
static uint64_t lea_target(uint64_t image, uint64_t at) {
    const unsigned char *l=(const unsigned char *)(uintptr_t)(image+at);
    if (!at || (l[0]&0xfb)!=0x48 || l[1]!=0x8d || (l[2]&0xc7)!=0x05) return 0;
    return (uint64_t)((int64_t)at+7+(int64_t)rel32(image,at+3));
}



/* The boot route (bbport_start.cpp): whether the start can be made now, before the title: the boot has read the save in
 * play and its save manager is idle. The Continue case's code is checked first (its save data interface load and
 * GetRestoreTaskSubnode call; the host's load step restores from that interface). 1 ready, 0 not yet, -1 this release
 * has no boot route. */
int runtime_start_boot_ready(int game, int code, uint64_t image) {
    const ContinueBuild *b=find_build(game,code);
    if (!b || !b->savemgr_lea) return -1;
    static const unsigned char load_rdi[3]={0x48,0x8b,0x3d};
    static const unsigned char call_seq[11]={0x48,0x8b,0x07,0xbe,0xc8,0x01,0x00,0x00,0x48,0x03,0x35};
    static const unsigned char call_tail[3]={0xff,0x50,0x40};
    if (b->iface_load && (!code_at(image,b->iface_load,load_rdi,3) || !code_at(image,b->subnode_call,call_seq,11) ||
        !code_at(image,b->subnode_call+15,call_tail,3))) return -1;
    /* The save in play read at the boot: the port saw a campaign save of this game mounted read-only and closed
     * (runtime_savedata.c). (GetRestoreTaskSubnode is no test of it: without a saved task it returns a default one.) */
    if (!runtime_savedata_campaign_reads() && runtime_savedata_has_campaign(game)) return 0;
    /* The boot's own save reads (the profile, the collection's, the save in play) are done: the save manager is idle,
     * by the game's own test. A start made while they still ran waited 10-12 s for its first save (runs s3, s5, s6). */
    const uint64_t mgr_at=lea_target(image,b->savemgr_lea);
    if (!mgr_at) return -1;
    const uint8_t *mgr=(const uint8_t *)(uintptr_t)(image+mgr_at);
    if (*(const volatile uint64_t *)(mgr+0x1d8)) {
        for (int i=0;i<4;++i) {
            const uint32_t st=*(const volatile uint32_t *)(mgr+0x40+i*0x70);
            if (st>5 || ((6u>>st)&1)) return 0;
        }
    }
    return 1;
}

/* The boot route: the title task has entered the menu host (ContinueBuild.entered; 1 when the release has no such wait).
 * Checked apart from the saves' 0.5 s of idle: the Continue follows the entry at once, before the title level loads. */
int runtime_start_boot_entered(int game, int code, uint64_t image) {
    const ContinueBuild *b=find_build(game,code);
    if (!b || !b->entered || !b->host) return 1;
    return *(const volatile uint32_t *)(uintptr_t)(image+b->host+b->entered)!=0;
}

/* boot: 0 at the title; 1 the boot route (the menu host's own load, never the main menu's item); 2 the boot route's
 * start item only, at the first frame hook (its set-up runs while the boot reads its saves: the load, at boot 1, then
 * comes before the title task asks for its title level; made after the reads, that came first, runs s11-s13). */
int runtime_start_continue(int game, int code, uint64_t image, int boot, const char **why) {
    const ContinueBuild *b=find_build(game,code);
    if (!b) {
        *why="this game's 1.00 code: the title's Continue is not located yet";
        return -1;
    }
    if (!code_at(image,b->handler+b->after_at,b->handler_after,sizeof(b->handler_after))) {
        *why="the menu handler is not where expected";
        return -1;
    }
    void *host=NULL;
    if (b->host) {
        /* lea r64, [rip+rel32] of the host in one of the game's own uses of it (U3: lea rdi before a handler call, U2:
         * lea rbx in the menu host's page code): its target must be the host. */
        if (lea_target(image,b->host_lea)!=b->host) { *why="the menu host is not where expected"; return -1; }
        host=(void *)(uintptr_t)(image+b->host);
    } else {
        host=(void *)(uintptr_t)runtime_menumouse_u2_host_now();
        if (!host) return 0;   /* (the menus are not built yet) */
    }
    const double t=now_s();
    const char *via=getenv("BB_START_VIA_TITLE");
    const int load_ok=code_at(image,b->load_step,load_prologue,sizeof(load_prologue)) &&
                      code_at(image,b->load_step+30,b->load_read,sizeof(b->load_read));
    const MenuHandler handler=(MenuHandler)(uintptr_t)(image+b->handler);
    /* The host's own load request (the default; BB_START_DIRECT=0 or BB_START_VIA_TITLE=1: the main menu's Continue
     * item). 2026-11-27 run s1: the direct load's picture is fine; the black pictures of runs 8/9 were stale captures. */
    const char *direct_env=getenv("BB_START_DIRECT");
    /* Uncharted 2: always the main menu's Continue item. Its case checks the save's level first and, when that check
     * fails, opens its own page (0x954cb513) before the load; the bare request 5 + load step left the picture black in
     * play (2026-11-27 run m4; the item: run u2b, picture fine). */
    const int direct=b->game==3 && (boot || !(direct_env && direct_env[0]=='0')) && !(via && via[0]=='1') && !title_route &&
                     load_ok;
    if (!load_ok && step==0) printf("Start: %s: the host's load step is not where expected: the main menu's Continue item\n",b->name);
    if (step==2) step=0;   /* (the fallback after the direct load: from the start item again) */
    if (boot==2 && step!=0) return 0;
    if (step==0) {
        /* The title item's case: the session's one-time set-up (the NP context with the player's NP ID, the profile
         * save, the friends' data request). The load needs it: without it the load request stopped on the "Friend
         * Stats are not available when offline" notice (2026-11-27 run 7). */
        printf("Start: %s: the title's start item, the session set-up (menu host %p)\n",b->name,host);
        fflush(stdout);
        handler(host,b->title_start,0);
        step=1; step_at=t;
        return 0;
    }
    /* (the friends' data request answers; the load at once after the item stayed at the title: run s13) */
    if (boot==2 || t-step_at<0.5) return 0;
    if (direct) {
        /* What the Continue item's case does, without the item: the host's load request and load step. */
        printf("Start: %s: the host's Continue load (request 5, load step)\n",b->name);
        fflush(stdout);
        *(volatile int *)((unsigned char *)host+b->request)=5;
        ((LoadStep)(uintptr_t)(image+b->load_step))(host,0);
        step=2;
        *why="the title's start item, then the menu host's own Continue load";
        return 1;
    }
    printf("Start: %s: the main menu's Continue\n",b->name);
    fflush(stdout);
    handler(host,b->continue_id,0);
    step=2;
    *why="the title's start item, then the main menu's Continue";
    return 1;
}

/* BB_START_TRACE=1 (diagnosis, bbport_start.cpp): from the frame hook, each change of the save manager's four request
 * slots (status +0x40, the op and data id in progress +0x48/+0x4c, the requested op and data id +0x5c/+0x60, the
 * request's frame +0x6c), its deferred-requests flag (+0x1e0) and the menu host's state (+8) and load request, with
 * the time since the first frame hook. */
void runtime_start_trace(int game, int code, uint64_t image, double ms) {
    const ContinueBuild *b=find_build(game,code);
    if (!b || !b->savemgr_lea) return;
    const uint64_t mgr_at=lea_target(image,b->savemgr_lea);
    if (!mgr_at) return;
    const uint8_t *mgr=(const uint8_t *)(uintptr_t)(image+mgr_at);
    static uint32_t last[4][6];
    static uint32_t last_host[3]={~0u,~0u,~0u};
    static int first=1;
    for (int i=0;i<4;++i) {
        const uint8_t *s=mgr+i*0x70;
        uint32_t v[6];
        v[0]=*(const volatile uint32_t *)(s+0x40); v[1]=*(const volatile uint32_t *)(s+0x48);
        v[2]=*(const volatile uint32_t *)(s+0x4c); v[3]=*(const volatile uint32_t *)(s+0x5c);
        v[4]=*(const volatile uint32_t *)(s+0x60); v[5]=*(const volatile uint32_t *)(s+0x6c);
        if (first || memcmp(v,last[i],sizeof(v))) {
            printf("StartTrace %8.1f ms: save slot %d status %u (op %u id %d) requested op %u id %d at frame %u\n",ms,i,
                   v[0],v[1],(int)v[2],v[3],(int)v[4],v[5]);
            memcpy(last[i],v,sizeof(v));
        }
    }
    uint32_t h[3]={*(const volatile uint8_t *)(mgr+0x1e0),0,0};
    if (b->host) {
        const uint8_t *host=(const uint8_t *)(uintptr_t)(image+b->host);
        h[1]=*(const volatile uint32_t *)(host+8); h[2]=*(const volatile uint32_t *)(host+b->request);
    }
    if (memcmp(h,last_host,sizeof(h))) {
        printf("StartTrace %8.1f ms: save manager deferred flag %u, menu host state %u, load request %u\n",ms,h[0],h[1],h[2]);
        memcpy(last_host,h,sizeof(h));
    }
    if (game==2 && code==102) {
        /* Uncharted 2 1.02: the render settings set-black-fade writes through the settings overrides (0x4c5a40): the
         * colour multipliers (settings block +0x610..0x618, 1 - fade), the fade (0x148203c), two brightness terms */
        static float last[6]={-1,-1,-1,-1,-1,-1};
        const uint64_t block=*(const volatile uint64_t *)(uintptr_t)(image+0x104ace8);
        float v[6]={0};
        if (block>0x10000) { v[0]=*(const volatile float *)(uintptr_t)(block+0x610); v[1]=*(const volatile float *)(uintptr_t)(block+0x614); v[2]=*(const volatile float *)(uintptr_t)(block+0x618); }
        v[3]=*(const volatile float *)(uintptr_t)(image+0x148203c);
        v[4]=*(const volatile float *)(uintptr_t)(image+0x104ed0c);
        v[5]=*(const volatile float *)(uintptr_t)(image+0x104e774);
        /* the title task's two render switches (its first update sets them to 1 for as long as it lives, 0x4d48b0) */
        static int last_sw=-1;
        const uint64_t blk2=*(const volatile uint64_t *)(uintptr_t)(image+0x104acd8);
        const int sw=*(const volatile uint8_t *)(uintptr_t)(image+0x1135f89)*2+(blk2>0x10000 ? *(const volatile uint8_t *)(uintptr_t)(blk2+0x5bf8) : 9);
        /* the title camera's flag (0x1486358: set by the title level's CameraControlFixed spawner 0x4d4560, cleared by
         * its end 0x4d4500): while it is 0 the title task's update puts the black fade at 1 every frame (0x4d48b0) */
        static int last_cam=-1;
        const int cam=*(const volatile uint8_t *)(uintptr_t)(image+0x1486358);
        if (sw!=last_sw || cam!=last_cam) {
            printf("StartTrace %8.1f ms: title switches %d %d, title camera flag %d\n",ms,sw/2,sw%2,cam);
            last_sw=sw; last_cam=cam;
        }
        /* the menu host's state (+0x1014), sub-state (+0x1018), fade (+0x101c, +0x1018 as float too) and its page count */
        {
            const uint8_t *h=(const uint8_t *)(uintptr_t)(image+0x1136640);
            static uint32_t lh[4]={~0u,~0u,~0u,~0u};
            uint32_t hv[4];
            memcpy(&hv[0],h+0x1014,4); memcpy(&hv[1],h+0x1018,4); memcpy(&hv[2],h+0x101c,4); memcpy(&hv[3],h+0x1010,4);
            if (memcmp(hv,lh,sizeof(hv))) {
                float f1,f2; memcpy(&f1,&hv[1],4); memcpy(&f2,&hv[2],4);
                printf("StartTrace %8.1f ms: U2 menu host state %u sub %u (%.3f) fade %.3f pages %u\n",ms,hv[0],hv[1],f1,f2,hv[3]);
                memcpy(lh,hv,sizeof(hv));
            }
        }
        if (memcmp(v,last,sizeof(v))) {
            printf("StartTrace %8.1f ms: fade settings mul %.3f %.3f %.3f fade %.3f b1 %.3f b2 %.3f\n",ms,v[0],v[1],v[2],v[3],v[4],v[5]);
            memcpy(last,v,sizeof(v));
        }
    }
    /* BB_START_DUMP=<file> (diagnosis): 12 s after the first frame hook, the render settings block (U2 1.02) into that
     * file, to compare a start at the boot with one at the title. */
    static int dumped;
    const char *dump=getenv("BB_START_DUMP");
    if (dump && !dumped && ms>20000.0 && game==2 && code==102) {
        dumped=1;
        const uint64_t block=*(const volatile uint64_t *)(uintptr_t)(image+0x104ace8);
        FILE *f=fopen(dump,"wb");
        if (f && block>0x10000) { fwrite((const void *)(uintptr_t)block,1,0x4000,f); }
        if (f) fclose(f);
        printf("StartTrace %8.1f ms: render settings block %#llx dumped to %s\n",ms,(unsigned long long)block,dump);
    }
    first=0;
    fflush(stdout);
}

/* BB_START_TRACE=1: the status of the save manager's request slot `i` (0-3), -1 without the boot route's addresses. */
int runtime_start_slot_status(int game, int code, uint64_t image, int i) {
    const ContinueBuild *b=find_build(game,code);
    const uint64_t mgr_at=b ? lea_target(image,b->savemgr_lea) : 0;
    if (!mgr_at) return -1;
    const uint8_t *mgr=(const uint8_t *)(uintptr_t)(image+mgr_at);
    return (int)*(const volatile uint32_t *)(mgr+0x40+i*0x70);
}

/* A fresh profile: Uncharted 3 asks for the game's language first (its first-start language list, menu item
 * 0xfdef355a; run frlang). Answered the game's own way, as picking a row does: the handler with that item and the row
 * whose language is the console language the port reports (BB_LANGUAGE, the launcher's language; 1 English) - the
 * case sets the language (0xf31ce0 / 1.00 0x5d2fc0) and saves the new profile. The rows: the item's table (1.02
 * image+0x1acd198, 1.00 +0x193a160): row i's language record index at +0x4a4+4i, the record's language code at
 * +8 + 0x38*index. 1 answered, 0 not this release or no such row. */
int runtime_start_answer_language(int game, int code, uint64_t image) {
    const ContinueBuild *b=find_build(game,code);
    if (!b || game!=3 || !b->host) return 0;
    const uint64_t table=code==102 ? 0x1acd198 : 0x193a160;
    static const unsigned char cmp_102[7]={0x41,0x81,0xff,0x5a,0x35,0xef,0xfd};
    const uint64_t cmp_at=code==102 ? 0x650889 : 0x1e7c09;
    if (!code_at(image,cmp_at,cmp_102,7) || lea_target(image,cmp_at+20)!=table) return 0;
    const char *v=getenv("BB_LANGUAGE");
    const int want=v ? atoi(v) : 1;
    const uint8_t *t=(const uint8_t *)(uintptr_t)(image+table);
    for (int i=0;i<32;++i) {
        const uint32_t rec=*(const volatile uint32_t *)(t+0x4a4+4*i);
        if (rec>64) break;
        const int lang=*(const volatile int32_t *)(t+8+0x38*(uint64_t)rec);
        if (lang==want) {
            printf("Start: %s: the first-start language list answered with row %d (language %d, as the console reports)\n",
                   b->name,i,want);
            fflush(stdout);
            ((MenuHandler)(uintptr_t)(image+b->handler))((void *)(uintptr_t)(image+b->host),0xfdef355au,i);
            return 1;
        }
    }
    printf("Start: %s: no row of the first-start language list has language %d\n",b->name,want);
    return 0;
}
