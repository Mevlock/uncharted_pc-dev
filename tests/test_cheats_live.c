/* The cheats' table and their switching in a running image (src/runtime_cheats.c) on a stand-in image: sites at
 * aligned and unaligned addresses (one locked write, the gate), two cheats on one site, a detour, kept bytes, a
 * hook's flag, a site the load-time rewrites moved, a jump target they moved.
 *   cc -std=c11 -O1 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_cheats_live.c src/runtime_cheats.c */
#include "runtime_cheats.h"
#include "runtime.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <time.h>
#endif

#define IMAGE_SIZE 0x4000
static unsigned char *image;

/* What the runtime gives runtime_cheats.c. */
void *runtime_near_image_alloc(size_t size) { (void)size; return image+0x3000; }
int runtime_code_swap16(void *at, uint16_t expect, uint16_t value) {
    if (((uintptr_t)at&63)==63) return -1;
    uint16_t now; memcpy(&now,at,2);
    if (now!=expect) return -1;
    memcpy(at,&value,2);
    return 0;
}
static int dev_text=1;
int runtime_dev_text_shown(void) { return dev_text; }
int runtime_dev_text_set(int shown) { dev_text=shown; return 0; }

static void wait_ms(unsigned ms) {
#ifdef _WIN32
    Sleep(ms);
#else
    nanosleep(&(struct timespec){0,ms*1000000l},NULL);
#endif
}
static void put(unsigned at, const char *hex) {
    for (unsigned i=0; hex[2*i]; ++i) { unsigned v; sscanf(hex+2*i,"%2x",&v); image[at+i]=(unsigned char)v; }
}
static int is(unsigned at, const char *hex) {
    for (unsigned i=0; hex[2*i]; ++i) { unsigned v; sscanf(hex+2*i,"%2x",&v); if (image[at+i]!=v) return 0; }
    return 1;
}
static void set(const char *name, int on) { assert(runtime_cheat_set(name,on)==1); runtime_cheats_frame(); }

int main(void) {
#ifdef _WIN32
    image=VirtualAlloc(NULL,IMAGE_SIZE,MEM_RESERVE|MEM_COMMIT,PAGE_EXECUTE_READWRITE);
#else
    image=mmap(NULL,IMAGE_SIZE,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
#endif
    assert(image && image!=(unsigned char *)-1);
    memset(image,0x90,IMAGE_SIZE);
    put(0x103,"7535");                         /* health: one byte changes */
    put(0x203,"e8c8acc2ff");                   /* ammo + noreload: a call inside one 8-byte unit (0x200) */
    put(0x30d,"e87e8aa6ff");                   /* grenades: a call across two units: the gate */
    put(0x473,"0f84bc010000"); put(0x500,"80bbca000000000f"); put(0x540,"488bbdc858ffff48");   /* a jump, two targets */
    put(0x601,"4c8d3dc0660501"); put(0x680,"e82b28e4ff4188c7");   /* a detour and where it goes on */
    put(0x73f,"e811223344");                   /* a site across two cache lines: not switched while running */
    put(0x800,"e811223344");                   /* a site the load-time rewrites then move */
    put(0x900,"7410"); put(0x912,"1122334455667788");   /* a site whose target they move */
    put(0xa00,"c6050000000001");               /* set at start only */
    image[0x2000]=0; image[0x2001]=1; image[0x2002]=7;
    const char *path="cheats-live-test.txt";
    FILE *f=fopen(path,"wb");
    assert(f);
    fputs("# test\n"
          "code health 103 7535 eb35 13a:9090909090909090\n"
          "code ammo 203 e8c8acc2ff 0f1f440000\n"
          "code noreload 203 e8c8acc2ff 0f1f440000\n"
          "code grenades 30d e87e8aa6ff 0f1f440000\n"
          "code jump 473 0f84bc010000 e9cf02000090 500:80bbca000000000f 540:488bbdc858ffff48\n"
          "detour detoured 601 4c8d3dc0660501 e9000000009090 41b401 680:e82b28e4ff4188c7\n"
          "code split 73f e811223344 0f1f440000\n"
          "code moved 800 e811223344 0f1f440000\n"
          "code target 900 7410 eb10 912:1122334455667788\n"
          "code wrong b00 e800000000 0f1f440000\n"
          "boot devmode a00 c6050000000001 c6050000000000\n"
          "keep noreload 2000 1\n"
          "keep nodof 2001 0\n"
          "keep unlock_rewards 2002 1\n"
          "flag onehit\n"
          "on ammo\n"
          "on devmode\n"
          "on nodof\n"
          "on nothing\n",f);
    fclose(f);
    runtime_cheats_load(path,image,IMAGE_SIZE);
    remove(path);
    assert(runtime_cheats_want_frame());
    /* on at start: written before the load-time rewrites; nothing is live before the start */
    assert(is(0x203,"0f1f440000") && is(0x103,"7535") && is(0xa00,"c6050000000000"));
    assert(!runtime_cheat_live("health") && !runtime_cheat_set("health",1));
    /* the load-time rewrites: a site and a target moved into thunks (jmp + int3) */
    put(0x800,"e900010000"); put(0x910,"e900010000cccccc");
    runtime_cheats_start(1);
    assert(runtime_cheat_live("health") && runtime_cheat_live("ammo") && runtime_cheat_live("noreload"));
    assert(runtime_cheat_live("grenades") && runtime_cheat_live("jump") && runtime_cheat_live("detoured"));
    assert(runtime_cheat_live("onehit") && runtime_cheat_live("nodof") && runtime_cheat_live("unlock_rewards"));
    assert(!runtime_cheat_live("split") && !runtime_cheat_live("moved") && !runtime_cheat_live("target"));
    assert(!runtime_cheat_live("wrong") && !runtime_cheat_live("devmode") && !runtime_cheat_live("unlock_chapters"));
    assert(!runtime_cheat_set("moved",1) && is(0x800,"e900010000"));
    /* asked for, then taken over at the frame start */
    assert(runtime_cheat_set("health",1)==1 && is(0x103,"7535"));
    runtime_cheats_frame();
    assert(is(0x103,"eb35"));
    set("health",0); assert(is(0x103,"7535"));
    /* one site, two cheats: on while either is */
    set("noreload",1); set("ammo",0); assert(is(0x203,"0f1f440000") && is(0x200,"909090"));
    set("noreload",0); assert(is(0x203,"e8c8acc2ff") && is(0x200,"909090") && image[0x208]==0x90);
    set("ammo",1); assert(is(0x203,"0f1f440000"));
    /* the gate */
    set("grenades",1); assert(is(0x30d,"0f1f440000"));
    set("grenades",0); assert(is(0x30d,"e87e8aa6ff"));
    set("jump",1); assert(is(0x473,"e9cf02000090"));
    set("jump",0); assert(is(0x473,"0f84bc010000"));
    /* the detour: jmp thunk; nop nop -- the thunk: its code, then a jump on to the target */
    set("detoured",1);
    assert(image[0x601]==0xe9 && is(0x606,"9090"));
    int32_t rel; memcpy(&rel,image+0x602,4);
    const unsigned char *thunk=image+0x606+rel;
    assert(thunk==image+0x3000 && !memcmp(thunk,"\x41\xb4\x01\xe9",4));
    memcpy(&rel,thunk+4,4);
    assert(thunk+8+rel==image+0x680);
    set("detoured",0); assert(is(0x601,"4c8d3dc0660501"));
    /* the hook's flag */
    assert(!runtime_cheat_onehit);
    set("onehit",1); assert(runtime_cheat_onehit==1);
    set("onehit",0); assert(!runtime_cheat_onehit);
    /* kept bytes: held while on (also against the game), the file's value once when off */
    wait_ms(250);
    assert(image[0x2001]==0 && image[0x2000]==0 && image[0x2002]==7);
    image[0x2001]=1; wait_ms(250); assert(image[0x2001]==0);
    set("nodof",0); wait_ms(250); assert(image[0x2001]==1);
    image[0x2001]=5; wait_ms(250); assert(image[0x2001]==5);
    set("unlock_rewards",1); wait_ms(250); assert(image[0x2002]==1);
    set("unlock_rewards",0); wait_ms(250); assert(image[0x2002]==7);
    /* developer mode's text: its own switch while developer mode runs */
    assert(runtime_cheat_live("devmode_text"));
    set("devmode_text",0); assert(dev_text==0);
    set("devmode_text",1); assert(dev_text==1);
    puts("cheats live: ok");
    return 0;
}
