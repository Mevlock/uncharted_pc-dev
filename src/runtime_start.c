/* BB_START_CONTINUE=1 (gpu/shim/bbport_start.cpp): the title's Continue, the game's own, run on the game's thread
 * from the menu manager's frame hook (runtime_checkpoint.c) once the title is up.
 *
 * Uncharted 3 loads its menus from data (runtime_exit_menu.c): each item has an id, and the menu host's item handler
 * (host, id, index; 1.02 image+0x64ce90, 1.00 image+0x1e54b0) runs what the item does when it is picked. The title's
 * item is BUTTON_TITLE_START (0x2bbbb5c5): the handler's case sets up the session and goes to the main menu page
 * (PAGE_PROFILE); the main menu's Continue is BUTTON_CONTINUE (0x161522f1): its case checks the save and starts the
 * load. Here the handler is called with those two ids, the title's first, the Continue's a few frames later (the main
 * menu page up), as picking them does. The host is the game's one menu host object (1.02 image+0x17bd080), which the
 * game's own calls of the handler pass (lea rdi of it at 1.02 image+0x76da2b, checked). */
#include "runtime.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define U3_TITLE_START 0x2bbbb5c5u
#define U3_CONTINUE 0x161522f1u

typedef void (__attribute__((sysv_abi)) *MenuHandler)(void *host, uint32_t id, int index);

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (double)t.tv_sec+(double)t.tv_nsec*1e-9;
}

/* The handler's code after the moved bytes of the exit menu's hook at its start (its 13 bytes go to the thunk). */
static const unsigned char u3_handler_102[]={0x48,0x81,0xec,0xe8,0x02,0x00,0x00,0x89,0x95,0x24,0xfd,0xff,0xff};

static int u3_continue(int code, uint64_t image, const char **why) {
    static int step;
    static double step_at;
    const uint64_t at=code==102 ? 0x64ce90 : 0x1e54b0;
    if (code!=102) { *why="Uncharted 3 1.00 code: the title's Continue is not checked in this release yet"; return -1; }
    if (memcmp((const void *)(uintptr_t)(image+at+13),u3_handler_102,sizeof(u3_handler_102))) {
        *why="Uncharted 3: the menu handler is not where expected";
        return -1;
    }
    /* lea rdi, [rip+0x104f64e] (the host); xor edx, edx; call the handler */
    static const unsigned char host_lea[]={0x48,0x8d,0x3d,0x4e,0xf6,0x04,0x01,0x31,0xd2,0xe8};
    if (memcmp((const void *)(uintptr_t)(image+0x76da2b),host_lea,sizeof(host_lea))) {
        *why="Uncharted 3: the menu host is not where expected";
        return -1;
    }
    void *host=(void *)(uintptr_t)(image+0x17bd080);
    const MenuHandler handler=(MenuHandler)(uintptr_t)(image+at);
    const double t=now_s();
    /* Direct (the default; BB_START_VIA_TITLE=1: the title's items as above): what the Continue item's case itself
     * does, without the title's items: the host's load request 5 (host+0x2980) and the host's load step
     * (1.02 image+0x6526a0, (host, 0)), which takes the request (case 5: the save load, the host's state 6). */
    static const unsigned char load_102[]={0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x53,0x48,0x83,0xec,0x78,0x48,0x89,0xfb};
    static const unsigned char load_req_102[]={0x8b,0x83,0x80,0x29,0x00,0x00,0xff,0xc8,0x83,0xf8,0x04};
    const char *via=getenv("BB_START_VIA_TITLE");
    if (!(via && via[0]=='1')) {
        if (memcmp((const void *)(uintptr_t)(image+0x6526a0),load_102,sizeof(load_102)) ||
            memcmp((const void *)(uintptr_t)(image+0x6526be),load_req_102,sizeof(load_req_102))) {
            printf("Start: Uncharted 3: the host's load step is not where expected: the title's items instead\n");
        } else {
            typedef void (__attribute__((sysv_abi)) *LoadStep)(void *host, int flag);
            printf("Start: Uncharted 3: the host's Continue load (request 5, load step; menu host %p)\n",host);
            fflush(stdout);
            *(volatile int *)((unsigned char *)host+0x2980)=5;
            ((LoadStep)(uintptr_t)(image+0x6526a0))(host,0);
            *why="Uncharted 3 menu host: Continue's load request and load step, no title item";
            return 1;
        }
    }
    if (step==0) {
        printf("Start: Uncharted 3: the title's start item (menu host %p)\n",host);
        fflush(stdout);
        handler(host,U3_TITLE_START,0);
        step=1; step_at=t;
        return 0;
    }
    if (t-step_at<0.5) return 0;   /* the main menu page comes up */
    printf("Start: Uncharted 3: the main menu's Continue\n");
    fflush(stdout);
    handler(host,U3_CONTINUE,0);
    *why="Uncharted 3 menu handler, BUTTON_TITLE_START then BUTTON_CONTINUE";
    return 1;
}

int runtime_start_continue(int game, int code, uint64_t image, const char **why) {
    if (game==3) return u3_continue(code,image,why);
    *why="the title's Continue is not located for this game yet";
    return -1;
}
