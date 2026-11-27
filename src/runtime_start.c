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
} ContinueBuild;

#define LOAD_PROLOGUE {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x53,0x48,0x83,0xec,0x78,0x48,0x89,0xfb}
static const unsigned char load_prologue[16]=LOAD_PROLOGUE;

static const ContinueBuild builds[]={
    {3,102,"Uncharted 3 1.02",0x64ce90,{0x48,0x81,0xec,0xe8,0x02,0x00,0x00,0x89,0x95,0x24,0xfd,0xff,0xff},
     0x17bd080,0x76da2b,{0x48,0x8d,0x3d,0x4e,0xf6,0x04,0x01,0x31,0xd2,0xe8},
     0x6526a0,0x2980,{0x8b,0x83,0x80,0x29,0x00,0x00,0xff,0xc8}},
    {2,102,"Uncharted 2 1.02",0x5c8840,{0x48,0x81,0xe4,0xe0,0xff,0xff,0xff,0x48,0x81,0xec,0x40,0x02,0x00},
     0,0,{0},
     0x5ccad0,0x27fc,{0x8b,0x83,0xfc,0x27,0x00,0x00,0xff,0xc8}},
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
void runtime_start_use_title_route(void) { title_route=1; }

int runtime_start_continue(int game, int code, uint64_t image, const char **why) {
    const ContinueBuild *b=NULL;
    for (size_t i=0;i<sizeof(builds)/sizeof(builds[0]);++i) if (builds[i].game==game && builds[i].code==code) b=&builds[i];
    if (!b) {
        *why=game==1 ? "Uncharted 1: the title's Continue is not located yet"
                     : "this game's 1.00 code: the title's Continue is not located yet";
        return -1;
    }
    if (!code_at(image,b->handler+13,b->handler_after,sizeof(b->handler_after))) {
        *why="the menu handler is not where expected";
        return -1;
    }
    void *host=NULL;
    if (b->host) {
        if (!code_at(image,b->host_lea,b->host_lea_code,sizeof(b->host_lea_code))) { *why="the menu host is not where expected"; return -1; }
        host=(void *)(uintptr_t)(image+b->host);
    } else {
        host=(void *)(uintptr_t)runtime_menumouse_u2_host_now();
        if (!host) return 0;   /* (the menus are not built yet) */
    }
    static int step;
    static double step_at;
    const double t=now_s();
    const char *via=getenv("BB_START_VIA_TITLE");
    const int load_ok=code_at(image,b->load_step,load_prologue,sizeof(load_prologue)) &&
                      code_at(image,b->load_step+30,b->load_read,sizeof(b->load_read));
    const MenuHandler handler=(MenuHandler)(uintptr_t)(image+b->handler);
    /* BB_START_DIRECT=1: the host's load request instead of the Continue item (2026-11-27 runs 8, 9: it reaches play
     * by the log, but the picture stayed black with no game frames counted: not the default until that is found). */
    const char *direct_env=getenv("BB_START_DIRECT");
    const int direct=direct_env && direct_env[0]=='1' && !(via && via[0]=='1') && !title_route && load_ok;
    if (!load_ok && step==0) printf("Start: %s: the host's load step is not where expected: the main menu's Continue item\n",b->name);
    if (step==2) step=0;   /* (the fallback after the direct load: from the start item again) */
    if (step==0) {
        /* The title item's case: the session's one-time set-up (the NP context with the player's NP ID, the profile
         * save, the friends' data request). The load needs it: without it the load request stopped on the "Friend
         * Stats are not available when offline" notice (2026-11-27 run 7). */
        printf("Start: %s: the title's start item, the session set-up (menu host %p)\n",b->name,host);
        fflush(stdout);
        handler(host,TITLE_START,0);
        step=1; step_at=t;
        return 0;
    }
    if (t-step_at<0.5) return 0;   /* (the friends' data request answers) */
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
    handler(host,CONTINUE_ID,0);
    step=2;
    *why="the title's start item, then the main menu's Continue";
    return 1;
}
