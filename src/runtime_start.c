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
#include "runtime_start_language.h"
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
    /* The title's start item's own set-up in its case (session_setup below), and where the case has the friends' table
     * reset inline (Uncharted 2 and 3 1.02), the game's own functions of it (the reset and the ready flag). */
    uint64_t setup_at, setup_reset, setup_ready;
    /* Uncharted 3: the start item case's main menu page ("mov esi, page; jmp" to its page push; session_page). */
    uint64_t page_at;
} ContinueBuild;

#define LOAD_PROLOGUE {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x53,0x48,0x83,0xec,0x78,0x48,0x89,0xfb}
static const unsigned char load_prologue[16]=LOAD_PROLOGUE;

static const ContinueBuild builds[]={
    {3,102,"Uncharted 3 1.02",0x64ce90,{0x48,0x81,0xec,0xe8,0x02,0x00,0x00,0x89,0x95,0x24,0xfd,0xff,0xff},
     0x17bd080,0x76da2b,{0x48,0x8d,0x3d,0x4e,0xf6,0x04,0x01,0x31,0xd2,0xe8},
     0x6526a0,0x2980,{0x8b,0x83,0x80,0x29,0x00,0x00,0xff,0xc8},
     0x650d9d,0x650de7,0x6516c4,TITLE_START,CONTINUE_ID,13,0x2690,0x6516af,0x12cd6c0,0x12cd780,0x65182f},
    {2,102,"Uncharted 2 1.02",0x5c8840,{0x48,0x81,0xe4,0xe0,0xff,0xff,0xff,0x48,0x81,0xec,0x40,0x02,0x00},
     0x1136640,0x5eba46,{0},
     0x5ccad0,0x27fc,{0x8b,0x83,0xfc,0x27,0x00,0x00,0xff,0xc8},
     0x5cb0e6,0x5cb0ef,0x5cb5d9,TITLE_START,CONTINUE_ID,13,0x27f8,0x5cb5c4,0xd5bd80,0xd5be40,0},
    /* Uncharted 1 1.02: the menu host's handler (0x148e80; the exit menu's hook takes its first 20 bytes): case 9 the
     * title's start (the same SaveManager request, 0x149e23), case 0x13 the main menu's Continue (seen picked with
     * BB_EXIT_MENU_IDS=1, run u1ids: the title's cross gives 8 then 9, the first main menu row 0x13; case 10 is New Game /
     * Chapter Select, its load step request 4 asks Yes/No first). The host: the game's own getter at 0x142c30
     * (lea rax, [host]; ret). */
    {1,102,"Uncharted 1 1.02",0x148e80,{0x4c,0x8b,0x25,0xb0,0x1c,0x80,0x00,0x49,0x8b,0x04,0x24,0x48,0x89},
     0xa7f048,0x142c30,{0},
     0x14ad70,0x91c,{0x8b,0x83,0x1c,0x09,0x00,0x00,0xff,0xc8},
     0,0,0x149e23,9,0x13,25,0,0x149e12,0,0,0},
    /* The 1.00 code (EU and US 1.00), found by the same code patterns in the 1.00 images: the same handler cases, host,
     * load step and request fields; the save manager from a lea of it in the handler (U1 and U3 1.00: lea rbx). */
    {3,100,"Uncharted 3 1.00",0x1e54b0,{0x48,0x81,0xec,0x08,0x03,0x00,0x00,0x89,0x95,0xfc,0xfc,0xff,0xff},
     0x1441ac0,0x2714bd,{0},
     0x1e99e0,0x2980,{0x8b,0x83,0x80,0x29,0x00,0x00,0xff,0xc8},
     0,0,0x1e7c3a,TITLE_START,CONTINUE_ID,13,0x2690,0x1e88a3,0,0,0x1e88da},
    {2,100,"Uncharted 2 1.00",0x29e980,{0x48,0x81,0xec,0x68,0x01,0x00,0x00,0x89,0x95,0x8c,0xfe,0xff,0xff},
     0xf2e350,0x249766,{0},
     0x2a2250,0x27fc,{0x8b,0x83,0xfc,0x27,0x00,0x00,0xff,0xc8},
     0,0,0x2a0659,TITLE_START,CONTINUE_ID,13,0x27f8,0x2a0e14,0,0,0},
    {1,100,"Uncharted 1 1.00",0x148a30,{0x4c,0x8b,0x25,0x60,0xde,0x83,0x00,0x49,0x8b,0x04,0x24,0x48,0x89},
     0xabb148,0x1429b0,{0},
     0x14a8b0,0x91c,{0x8b,0x83,0x1c,0x09,0x00,0x00,0xff,0xc8},
     0,0,0x149e04,9,0x13,25,0,0x1499af,0,0,0},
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
void runtime_start_release_title_level(int title); /* probe.c */
extern int runtime_start_u1_boot_reads;            /* probe.c: Uncharted 1 1.02 reads the save in play at the boot */
/* (the title's items from here on: the title task gets its title level) */
void runtime_start_use_title_route(void) { title_route=1; step=0; runtime_start_release_title_level(1); }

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



/* The session set-up of the title's start item (BUTTON_TITLE_START; Uncharted 1: its case 9), made without the item.
 * Picking the item runs, in each game's menu handler, the case's own set-up and then the UI: the main menu page and the
 * handler's select sound (U2/U3: the menu sound 0 at the handler's end, U2 1.02 0x5cc200(0); U1: "select",
 * 0x14e9e0), which the start played under the cover (the click heard at a U2 Continue). The set-up, the same in all three
 * games:
 *   1.02: once (a flag of its own): the save manager's request (1, data id 0xb, 0, 5, -1), then
 *   all: the friends' data table reset (FriendStats: its counters, 100 rows) and its ready flag (+0x28c8 = 1).
 * The load needs it: without it the Continue stopped on the "Friend Stats are not available when offline" notice
 * (2026-11-27 run 7). Uncharted 2 and 3 1.02 have the reset inline in the case; their out-of-line copies (no callers
 * left) are the same code, checked against the inline one's globals. Read from the case's code (checked byte by byte):
 *   [mov al, [flag]; test al, al; jne; mov byte [flag], 1; lea rdi, [mgr]; esi 1, edx 0xb, ecx 0, r8d 5, r9d -1;
 *    call SetRequest]   then   lea rbx, [obj]; mov rdi, rbx; call reset; mov rdi, rbx; call ready
 *                         or   lea rax, [obj]; (the reset inline)
 * 1 made (or made before: the flag), -1 the code is not as expected. */
typedef int (__attribute__((sysv_abi)) *SetRequestFn)(void *mgr, uint32_t op, int id, int a, int slot, int b);
typedef void (__attribute__((sysv_abi)) *ObjFn)(void *obj);

static uint64_t rip_at(uint64_t image, uint64_t insn, int disp_off, int len) {
    return (uint64_t)((int64_t)insn+len+(int64_t)rel32(image,insn+(uint64_t)disp_off));
}

static int session_setup(const ContinueBuild *b, uint64_t image) {
    if (!b->setup_at) return -1;
    const unsigned char *c=(const unsigned char *)(uintptr_t)(image+b->setup_at);
    uint64_t at=b->setup_at, flag=0, mgr=0, request=0;
    if (c[0]==0x8a && c[1]==0x05) {
        static const unsigned char req[24]={0xbe,0x01,0,0,0,0xba,0x0b,0,0,0,0x31,0xc9,0x41,0xb8,0x05,0,0,0,
                                            0x41,0xb9,0xff,0xff,0xff,0xff};
        flag=rip_at(image,at,2,6);
        at+=6;
        if (!code_at(image,at,(const unsigned char *)"\x84\xc0",2)) return -1;
        at+=2;
        const unsigned char *j=(const unsigned char *)(uintptr_t)(image+at);
        if (j[0]==0x75) at+=2; else if (j[0]==0x0f && j[1]==0x85) at+=6; else return -1;
        j=(const unsigned char *)(uintptr_t)(image+at);
        if (j[0]!=0xc6 || j[1]!=0x05 || j[6]!=1 || rip_at(image,at,2,7)!=flag) return -1;
        at+=7;
        if (!code_at(image,at,(const unsigned char *)"\x48\x8d\x3d",3)) return -1;
        mgr=rip_at(image,at,3,7);
        at+=7;
        if (!code_at(image,at,req,sizeof(req))) return -1;
        at+=sizeof(req);
        if (*(const unsigned char *)(uintptr_t)(image+at)!=0xe8) return -1;
        request=rip_at(image,at,1,5);
        at+=5;
    }
    uint64_t obj=0, reset=0, ready=0;
    static const unsigned char calls[]={0x48,0x8d,0x1d,0,0,0,0,0x48,0x89,0xdf,0xe8,0,0,0,0,0x48,0x89,0xdf,0xe8};
    if (code_at(image,at,calls,3) && code_at(image,at+7,calls+7,4) && code_at(image,at+15,calls+15,4)) {
        obj=rip_at(image,at,3,7);
        reset=rip_at(image,at+10,1,5);
        ready=rip_at(image,at+18,1,5);
    } else if (code_at(image,at,(const unsigned char *)"\x48\x8d\x05",3) && b->setup_reset && b->setup_ready) {
        /* inline: lea rax, [obj]; mov dword [rax+0x28ac], 0; ...; mov dword [G1], 0 (+56); ...; mov dword [G2], 0
         * (+80); lea r12, [table] (+90). The out-of-line reset: the same with rdi, G1 at +53, G2 at +77, lea r14 at +87. */
        static const unsigned char inl[10]={0xc7,0x80,0xac,0x28,0,0,0,0,0,0};
        static const unsigned char fn[20]={0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x53,0x50,0xc7,0x87,0xac,0x28,0,0,0,0,0,0};
        static const unsigned char rdy[8]={0xc6,0x87,0xc8,0x28,0,0,1,0xc3};
        const uint64_t r=b->setup_reset;
        if (!code_at(image,at+7,inl,sizeof(inl)) || !code_at(image,r,fn,sizeof(fn)) ||
            !code_at(image,b->setup_ready,rdy,sizeof(rdy)) ||
            !code_at(image,at+56,(const unsigned char *)"\xc7\x05",2) || !code_at(image,r+53,(const unsigned char *)"\xc7\x05",2) ||
            !code_at(image,at+80,(const unsigned char *)"\xc7\x05",2) || !code_at(image,r+77,(const unsigned char *)"\xc7\x05",2) ||
            !code_at(image,at+90,(const unsigned char *)"\x4c\x8d\x25",3) || !code_at(image,r+87,(const unsigned char *)"\x4c\x8d\x35",3) ||
            rip_at(image,at+56,2,10)!=rip_at(image,r+53,2,10) || rip_at(image,at+80,2,10)!=rip_at(image,r+77,2,10) ||
            rip_at(image,at+90,3,7)!=rip_at(image,r+87,3,7)) return -1;
        obj=rip_at(image,at,3,7);
        reset=r;
        ready=b->setup_ready;
    } else {
        return -1;
    }
    /* as the case has it: the once flag skips only the request (its jne), the table reset and the ready flag follow */
    volatile unsigned char *once=flag ? (volatile unsigned char *)(uintptr_t)(image+flag) : NULL;
    if (once && !*once) {
        *once=1;
        if (request) ((SetRequestFn)(uintptr_t)(image+request))((void *)(uintptr_t)(image+mgr),1,0xb,0,5,-1);
    }
    ((ObjFn)(uintptr_t)(image+reset))((void *)(uintptr_t)(image+obj));
    ((ObjFn)(uintptr_t)(image+ready))((void *)(uintptr_t)(image+obj));
    return 1;
}

/* Uncharted 3: the page the start item's case opens (its main menu, 0x82d5c00b, when there is a save), with the
 * host's own page push (1.02 0x651940, 1.00 0x1e89f0: host, page, 0, 0; a forward push plays no sound, only going back
 * does), made just before the host's Continue load, as the game's own Continue from its main menu has it (page stack:
 * the title, the main menu; run tr3_title). A checkpoint jump at the boot gets it too (its pause menu in play: runs
 * p3_ckpt, q3_ckpt). Read from the case: mov esi, page; jmp; and there xor edx, edx; xor ecx, ecx; mov rdi, r13; call
 * push. 1 opened, 0 not this release, -1 the code is not as expected. */
typedef int (__attribute__((sysv_abi)) *PagePush)(void *host, uint32_t page, int back, int other);

static int session_page(const ContinueBuild *b, uint64_t image, void *host) {
    if (!b->page_at) return 0;
    const unsigned char *c=(const unsigned char *)(uintptr_t)(image+b->page_at);
    static const unsigned char push[8]={0x31,0xd2,0x31,0xc9,0x4c,0x89,0xef,0xe8};
    if (c[0]!=0xbe || c[5]!=0xe9) return -1;
    uint32_t page;
    memcpy(&page,c+1,4);
    const uint64_t block=rip_at(image,b->page_at+5,1,5);
    if (page!=0x82d5c00bu || !code_at(image,block,push,sizeof(push))) return -1;
    const uint64_t fn=rip_at(image,block+7,1,5);
    ((PagePush)(uintptr_t)(image+fn))(host,page,0,0);
    return 1;
}

/* bbport_start.cpp: a checkpoint start at the boot: Uncharted 3's host gets the same page before the jump (its pause
 * menu in play, as above). 1 opened, 0 nothing to do, -1 the code is not as expected. */
int runtime_start_menu_page(int game, int code, uint64_t image) {
    const ContinueBuild *b=find_build(game,code);
    if (!b || !b->page_at || !b->host) return 0;
    if (lea_target(image,b->host_lea)!=b->host) return -1;
    const int r=session_page(b,image,(void *)(uintptr_t)(image+b->host));
    if (r>0) {
        printf("Start: %s: the host's main menu page opened (no sound), for its pause menu in play\n",b->name);
        fflush(stdout);
    }
    return r;
}

/* The boot route (bbport_start.cpp): whether the start can be made now, before the title: the boot has read the save in
 * play and its save manager is idle. The Continue case's code is checked first (its save data interface load and
 * GetRestoreTaskSubnode call; the host's load step restores from that interface). 1 ready, 0 not yet, -1 this release
 * has no boot route. */
int runtime_start_boot_ready(int game, int code, uint64_t image) {
    const ContinueBuild *b=find_build(game,code);
    if (!b || !b->savemgr_lea) return -1;
    /* Uncharted 1 1.02 reads the save in play at the boot only with probe.c's patch of its save manager's first update
     * (else with its front end, behind the title): without it, no boot route. */
    if (game==1 && code==102 && !runtime_start_u1_boot_reads) return -1;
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
    if (step==2) step=0;   /* (the fallback after the direct load: from the start item again) */
    if (boot && !(via && via[0]=='1') && !title_route) {
        /* The boot route, all three games: the start item's session set-up without the item (session_setup: no main
         * menu page, no menu sound), then what each game's Continue case does once the save's level is there (U1 its
         * 0x14b0b0 with 5, U2 its case of BUTTON_CONTINUE, U3 the same): the host's load request 5 and its load step.
         * (Uncharted 2's black picture in play with this load, run m4, was the title task's later entry into the menu
         * host, runtime_start_boot_entered; the Continue follows it.) */
        if (!load_ok) { *why="the host's load step is not where expected"; return -1; }
        if (boot==2 && step!=0) return 0;
        if (step==0) {
            if (session_setup(b,image)<0) { *why="the title's start item's set-up is not where expected"; return -1; }
            printf("Start: %s: the session set-up of the title's start item, without the item (no menu page, no menu "
                   "sound)\n",b->name);
            fflush(stdout);
            step=1; step_at=t;
            return 0;
        }
        /* The load once the set-up's own save request is done too (the save manager idle by the game's test; the set-up
         * is normally made at the first frame hook, long before the boot's reads end). */
        if (boot==2 || runtime_start_boot_ready(b->game,b->code,image)!=1) return 0;
        /* Uncharted 3: first the start item's main menu page above the title page (session_page). */
        if (session_page(b,image,host)<0) { *why="the start item's main menu page is not where expected"; return -1; }
        printf("Start: %s: the host's Continue load (request 5, load step)%s\n",b->name,
               b->page_at ? ", over the start item's main menu page" : "");
        fflush(stdout);
        *(volatile int *)((unsigned char *)host+b->request)=5;
        ((LoadStep)(uintptr_t)(image+b->load_step))(host,0);
        step=2;
        *why="the start item's session set-up, then the menu host's own Continue load";
        return 1;
    }
    /* The title route (BB_START_VIA_TITLE=1, the fallback): the title's items, as picking them does. Uncharted 3: the
     * start item, then the host's own load (BB_START_DIRECT=0: the main menu's Continue item); Uncharted 1 and 2 the
     * main menu's Continue item (its case checks the save's level first and, when that check fails, opens its own page
     * before the load). */
    const int direct=b->game==3 && !(direct_env && direct_env[0]=='0') && !(via && via[0]=='1') && !title_route && load_ok;
    if (!load_ok && step==0) printf("Start: %s: the host's load step is not where expected: the main menu's Continue item\n",b->name);
    if (step==0) {
        printf("Start: %s: the title's start item, the session set-up (menu host %p)\n",b->name,host);
        fflush(stdout);
        handler(host,b->title_start,0);
        step=1; step_at=t;
        return 0;
    }
    if (t-step_at<0.5) return 0;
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
    if (game==3 && code==102) {
        /* Uncharted 3 1.02 menu host (0x17bd080): mode +0xc, page index +0xdb0 and the page there (+0x8b0), the in-game
         * flag +0xdf4, the title entry count +0x2690 and +0x2694, +0xdbc (pause gates in 0x6534e0) */
        const uint8_t *host=(const uint8_t *)(uintptr_t)(image+0x17bd080);
        static uint64_t lv[7]={~0ull,~0ull,~0ull,~0ull,~0ull,~0ull,~0ull};
        const uint32_t idx=*(const volatile uint32_t *)(host+0xdb0);
        uint64_t v[7];
        v[0]=*(const volatile uint32_t *)(host+0xc); v[1]=idx;
        v[2]=idx<0x80 ? *(const volatile uint64_t *)(host+0x8b0+8*(uint64_t)idx) : 0;
        v[3]=*(const volatile uint8_t *)(host+0xdf4); v[4]=*(const volatile uint32_t *)(host+0x2690);
        v[5]=*(const volatile uint32_t *)(host+0x2694); v[6]=*(const volatile uint32_t *)(host+0xdbc);
        if (memcmp(v,lv,sizeof(v))) {
            printf("StartTrace %8.1f ms: U3 host mode %llu page index %llu page %#llx in-game %llu entries %llu +2694 %llu "
                   "+dbc %llu\n",ms,(unsigned long long)v[0],(unsigned long long)v[1],(unsigned long long)v[2],
                   (unsigned long long)v[3],(unsigned long long)v[4],(unsigned long long)v[5],(unsigned long long)v[6]);
            memcpy(lv,v,sizeof(v));
        }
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

/* Uncharted 3's first-start language list (a new install; run frlang): whether it is what the title shows now.
 * The game's own choice, in its menu host's title entry (1.02 0x64c3a3 / 1.00 0x1e497d): the list's page 0xaf74f029
 * when the loaded collection profile (SAVEDATA0CC) has no language chosen yet (none loaded, or its byte +0xd8 is 0) AND
 * this copy has Greek or Czech text (the European releases; the others never ask: the game takes the console's
 * language itself); else the title's page 0x37656388. So the port does not predict it from the save files: it reads
 * which page the host has up (its page stack +0x8b0, the index +0xdb0, a page's id +0x10; the same in 1.00 and 1.02).
 * 1 the language list, 0 the title's own page (no list this time), -1 neither yet, -2 not this release. */
#define U3_LANGUAGE_PAGE 0xaf74f029u
#define U3_TITLE_PAGE 0x37656388u
int runtime_start_language_list(int game, int code, uint64_t image) {
    const ContinueBuild *b=find_build(game,code);
    if (!b || game!=3 || !b->host) return -2;
    static const unsigned char pick_page[5]={0xb9,0x29,0xf0,0x74,0xaf}; /* mov ecx, 0xaf74f029 */
    if (!code_at(image,code==102 ? 0x64c3d6 : 0x1e49b3,pick_page,5)) return -2;
    const uint8_t *host=(const uint8_t *)(uintptr_t)(image+b->host);
    /* the choice is made at the title task's first entry into the host (its entry count, host+0x2690) */
    if (b->entered && !*(const volatile uint32_t *)(host+b->entered)) return -1;
    const uint32_t index=*(const volatile uint32_t *)(host+0xdb0);
    const uint64_t page=index<0x80 ? *(const volatile uint64_t *)(host+0x8b0+8*(uint64_t)index) : 0;
    if (page<0x10000) return -1;
    const uint32_t id=*(const volatile uint32_t *)(uintptr_t)(page+0x10);
    return id==U3_LANGUAGE_PAGE ? 1 : id==U3_TITLE_PAGE ? 0 : -1;
}

/* The first-start language list is up (above): answered the game's own way, as picking a row does: the handler with
 * the list's item 0xfdef355a and the row - its case sets the language (0xf31ce0 / 1.00 0x5d2fc0), saves the profile
 * and goes on to the title's page. Which row: the game's language for the console's system language (the launcher's
 * Language, BB_LANGUAGE) by the game's own rule, looked up in the rows this copy's list has - both read from the
 * game's language manager (runtime_start_language.c; the handler's case reads the same table: 1.02 image+0x1acd198,
 * 1.00 +0x193a160, checked against its lea). Until 0.3.6.69-test3 the row was the one whose game language id equalled
 * the PS4 language id (two different numberings): English (1) gave the game's language 1, French.
 * 1 answered (with English when this copy has no row for the system language); 0 not: this release is not known, the
 * manager does not look as expected, or the copy has neither that language nor English - the list stays up for the
 * player to pick. */
int runtime_start_answer_language(int game, int code, uint64_t image) {
    const ContinueBuild *b=find_build(game,code);
    if (!b || game!=3 || !b->host) return 0;
    const uint64_t table=code==102 ? 0x1acd198 : 0x193a160;
    static const unsigned char cmp_102[7]={0x41,0x81,0xff,0x5a,0x35,0xef,0xfd};
    const uint64_t cmp_at=code==102 ? 0x650889 : 0x1e7c09;
    if (!code_at(image,cmp_at,cmp_102,7) || lea_target(image,cmp_at+20)!=table) {
        printf("Start: %s: the first-start language list's code is not as the port knows it: not answered\n",b->name);
        return 0;
    }
    StartLanguageList list;
    const char *why=runtime_start_language_read((const uint8_t *)(uintptr_t)(image+table),(uintptr_t)image,
                                                (uintptr_t)image+runtime_image_size(),&list);
    const char *v=getenv("BB_LANGUAGE");
    const int reported=v ? atoi(v) : 1;
    if (!why && list.system!=reported) why="the game's system language is not the one the port reported";
    if (why) {
        printf("Start: %s: the first-start language list is not answered: %s\n",b->name,why);
        fflush(stdout);
        return 0;
    }
    char rows[START_LANGUAGE_RECORDS*56];
    size_t n=0;
    rows[0]=0;
    for (int r=0;r<list.rows && n<sizeof(rows)-56;++r)
        n+=(size_t)snprintf(rows+n,sizeof(rows)-n,"%s%d %s (game %d, PS4 %d)",r ? ", " : "",r,
                            list.row[r].name[0] ? list.row[r].name : "?",list.row[r].record,list.row[r].system);
    printf("Start: %s: the first-start language list has %d rows: %s\n",b->name,list.rows,rows);
    int fallback=0;
    if (list.pick<0) {
        /* The launcher's Language is not in this copy (e.g. Japanese on a European release): English, the language every
         * release has (the game's language 0; the game itself falls back to the copy's first language, English in every
         * entry of its title table) -- the user's choice (2026-12-01), rather than stopping at the list. */
        for (int r=0;r<list.rows;++r) if (list.row[r].record==0) { list.pick=r; break; }
        if (list.pick<0) {
            printf("Start: %s: this copy's list has neither the system language %d nor English: the list is not answered, "
                   "pick the language in it\n",b->name,list.system);
            fflush(stdout);
            return 0;
        }
        fallback=1;
        if (list.id<0) printf("Start: %s: the game has no language for the system language %d (the launcher's Language): "
                              "English instead\n",b->name,list.system);
        else printf("Start: %s: this copy's list has no row for the system language %d (the game's language %d; the "
                    "launcher's Language): English instead\n",b->name,list.system,list.id);
    }
    const StartLanguageRow *row=&list.row[list.pick];
    if (fallback) {
        printf("Start: %s: the first-start language list answered with row %d: %s (English: the launcher's Language is not "
               "in this copy)\n",b->name,list.pick,row->name[0] ? row->name : "?");
        fflush(stdout);
        ((MenuHandler)(uintptr_t)(image+b->handler))((void *)(uintptr_t)(image+b->host),0xfdef355au,list.pick);
        return 1;
    }
    printf("Start: %s: the first-start language list answered with row %d: %s (the game's language %d for the system "
           "language %d, the launcher's Language)\n",b->name,list.pick,row->name[0] ? row->name : "?",row->record,
           list.system);
    fflush(stdout);
    ((MenuHandler)(uintptr_t)(image+b->handler))((void *)(uintptr_t)(image+b->host),0xfdef355au,list.pick);
    return 1;
}

/* Uncharted 1's trophies on a start straight into play. U1 starts its trophy manager (NpTrophyManager's start:
 * its trophy thread creates and registers the trophy context, then takes the unlocks) in one place only: its front
 * end's entry, once (a flag of the game's own) and when the title table gives the title trophies (app+0x39c2). A
 * start straight into play (BB_START_CONTINUE / BB_START_CHECKPOINT at the boot, the benchmark) never enters that
 * front end, so the context was never made and every trophy earned in that session was lost (0 of 19 U1 direct starts
 * in the logs registered one; U2 and U3 start theirs at the boot, U1's normal start through its title is fine). Here
 * the start makes that same call when its load begins, on the game's thread, with the game's own test and flag:
 * a start at the title (the front end entered) finds the flag set and does nothing.
 *
 * The front end's code (1.02 0x14b485, 1.00 0x14afc5; EU and US the same executables): cmp byte [r12+0x39c2], 0;
 * je; mov al, [rip+flag]; test al, al; jne; lea rdi, [rip+manager]; call start; mov byte [rip+flag], 1. Every target
 * is read from those instructions, which are checked byte for byte first (the rel32s excepted), and the start's own
 * first bytes (push rbp ... mov ax, [rax+0x39c2]: the same test of the title's trophies). */
typedef void (__attribute__((sysv_abi)) *TrophyStartFn)(void *manager);
void runtime_start_u1_trophies(int game, int code, uint64_t image) {
    static int done;
    if (game!=1 || done) return;
    done=1;
    const uint64_t site=code==102 ? 0x14b485 : code==100 ? 0x14afc5 : 0;
    static const unsigned char test[]={0x41,0x80,0xbc,0x24,0xc2,0x39,0x00,0x00,0x00,0x74};
    static const unsigned char start_code[]={0x55,0x48,0x89,0xe5,0x53,0x50,0x48,0x89,0xfb,0x48,0x8d,0x05};
    static const unsigned char start_test[]={0x66,0x8b,0x80,0xc2,0x39,0x00,0x00,0x84,0xc0};
    const unsigned char *c=(const unsigned char *)(uintptr_t)(image+site);
    if (!site || !code_at(image,site,test,sizeof(test)) || c[11]!=0x8a || c[12]!=0x05 || c[17]!=0x84 || c[18]!=0xc0 ||
        c[19]!=0x75 || c[21]!=0x48 || c[22]!=0x8d || c[23]!=0x3d || c[28]!=0xe8 || c[33]!=0xc6 || c[34]!=0x05 ||
        c[39]!=0x01) {
        printf("Start: Uncharted 1's trophy start is not where expected in this release: trophies may not be set up "
               "on this start\n");
        fflush(stdout);
        return;
    }
    const uint64_t flag=site+17+(int64_t)rel32(image,site+13), manager=site+28+(int64_t)rel32(image,site+24),
                   start=site+33+(int64_t)rel32(image,site+29), flag_store=site+40+(int64_t)rel32(image,site+35);
    if (flag!=flag_store || !code_at(image,start,start_code,sizeof(start_code)) ||
        !code_at(image,start+16,start_test,sizeof(start_test))) {
        printf("Start: Uncharted 1's trophy start is not where expected in this release: trophies may not be set up "
               "on this start\n");
        fflush(stdout);
        return;
    }
    volatile unsigned char *started=(volatile unsigned char *)(uintptr_t)(image+flag);
    const uint64_t app=start+16+(int64_t)rel32(image,start+12); /* the start's lea rax, [rip+app] */
    if (!*(volatile unsigned char *)(uintptr_t)(image+app+0x39c2)) {
        printf("Start: Uncharted 1: this title has no trophies (its title table)\n");
        fflush(stdout);
        return;
    }
    if (*started) {
        printf("Start: Uncharted 1's trophies are set up already (its front end)\n");
        fflush(stdout);
        return;
    }
    ((TrophyStartFn)(uintptr_t)(image+start))((void *)(uintptr_t)(image+manager));
    *started=1;
    printf("Start: Uncharted 1's trophies set up as its front end does (a start straight into play skips it)\n");
    fflush(stdout);
}
