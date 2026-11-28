/* The cheats' table, their stubs and their switching (src/runtime_cheats.c) on a stand-in image of real code that
 * the test runs: a site of plain instructions, one with a rip-relative operand and a conditional jump, a call two
 * cheats share, a site another load-time patch changed, kept bytes, a hook's flag, a boot site.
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

#define IMAGE_SIZE 0x3000
static unsigned char *image;   /* the image, then (as the runtime's memory near it) room for the stubs */

/* What the runtime gives runtime_cheats.c. */
void *runtime_near_image_alloc(size_t size) { assert(size<=0x2000); return image+IMAGE_SIZE; }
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
static void put_rel(unsigned at, unsigned from_end, unsigned to) {
    const int32_t rel=(int32_t)to-(int32_t)from_end;
    memcpy(image+at,&rel,4);
}
static int is(unsigned at, const char *hex) {
    for (unsigned i=0; hex[2*i]; ++i) { unsigned v; sscanf(hex+2*i,"%2x",&v); if (image[at+i]!=v) return 0; }
    return 1;
}
static int run(unsigned at) { return ((int (*)(void))(void *)(image+at))(); }
static void set(const char *name, int on) { assert(runtime_cheat_set(name,on)==1); runtime_cheats_frame(); }
/* The red zone pass's answer: the function at 0x800 keeps data below rsp. */
static int keeps_red_zone(uint64_t offset) { return offset>=0x800 && offset<0x880; }

int main(void) {
#ifdef _WIN32
    image=VirtualAlloc(NULL,IMAGE_SIZE+0x2000,MEM_RESERVE|MEM_COMMIT,PAGE_EXECUTE_READWRITE);
#else
    image=mmap(NULL,IMAGE_SIZE+0x2000,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
#endif
    assert(image && image!=(unsigned char *)-1);
    memset(image,0xcc,IMAGE_SIZE+0x2000);
    /* a: mov eax, 7; ret -- the cheat: mov eax, 9 */
    put(0x100,"b807000000c3");
    /* b: cmp dword [rip+data], 1; je two; mov eax, 1; ret; two: mov eax, 2; ret -- the cheat: always two */
    put(0x200,"833d0000000001" "7406" "b801000000c3" "b802000000c3");
    put_rel(0x202,0x207,0x2000);
    /* c: xor eax, eax; call five; ret -- the cheat: the call dropped. five: mov eax, 5; ret */
    put(0x300,"31c0e800000000c3");
    put_rel(0x303,0x307,0x380);
    put(0x380,"b805000000c3");
    /* d: mov eax, 3; ret -- a site another load-time patch changes before the stubs go in */
    put(0x400,"b803000000c3");
    put(0xa00,"c6050000000001");               /* set at start only */
    /* half: two parts, the second not in the image (left out at load) -- never half on */
    put(0x600,"b80a000000c3");
    /* pair: a boot site and a code site another load-time patch changes -- the boot site is put back */
    put(0x700,"b803000000c3");
    put(0xb00,"c6050000000001");
    /* red: a site in a function that keeps data below rsp -- left as the game's code, the cheat stays off */
    put(0x800,"b807000000c3");
    memset(image+0x2000,0,0x20);
    image[0x2011]=1; image[0x2012]=7;
    char call[16], rel[16];
    snprintf(call,sizeof(call),"%02x%02x%02x%02x%02x",image[0x302],image[0x303],image[0x304],image[0x305],image[0x306]);
    snprintf(rel,sizeof(rel),"%02x%02x%02x%02x",image[0x202],image[0x203],image[0x204],image[0x205]);
    const char *path="cheats-live-test.txt";
    FILE *f=fopen(path,"wb");
    assert(f);
    fprintf(f,"# test\n"
              "stub a 100 b807000000 b807000000e9[105] b809000000e9[105]\n"
              "stub b 200 833d%s017406 833d[2000:1]010f84[20f]e9[209] e9[20f]\n"
              "call c 302 %s\n"
              "call c2 302 %s\n"
              "stub d 400 b803000000 b803000000e9[405] b804000000e9[405]\n"
              "stub wrong 500 b801000000 b801000000e9[505] b802000000e9[505]\n"
              "stub far 100 b807000000 b807000000e9[105] b809000000e9[105]\n"
              "boot devmode a00 c6050000000001 c6050000000000\n"
              "stub half 600 b80a000000 b80a000000e9[605] b80b000000e9[605]\n"
              "stub half 680 b801000000 b801000000e9[685] b802000000e9[685]\n"
              "boot pair b00 c6050000000001 c6050000000000\n"
              "stub pair 700 b803000000 b803000000e9[705] b804000000e9[705]\n"
              "stub red 800 b807000000 b807000000e9[805] b809000000e9[805]\n"
              "keep c2 2010 1\n"
              "keep nodof 2011 0\n"
              "keep unlock_rewards 2012 1\n"
              "flag onehit\n"
              "on b\n"
              "on devmode\n"
              "on nodof\n"
              "on nothing\n"
              "on half\n"
              "on pair\n"
              "on red\n",rel,call,call);
    fclose(f);
    runtime_cheats_load(path,image,IMAGE_SIZE);
    remove(path);
    assert(runtime_cheats_want_frame());
    /* the boot site is written at once; the code sites are still the game's */
    assert(is(0xa00,"c6050000000000") && is(0x100,"b807000000") && image[0x302]==0xe8);
    assert(is(0xb00,"c6050000000000"));        /* (pair's boot site, on at start) */
    assert(run(0x100)==7 && run(0x200)==1 && run(0x300)==5);
    assert(!runtime_cheat_live("a") && !runtime_cheat_set("a",1));
    put(0x400,"b806000000");                   /* another load-time patch */
    put(0x700,"b806000000");
    runtime_cheats_install(keeps_red_zone);
    runtime_cheats_check();
    /* half: its installed part runs the game's code; pair: its boot site is the game's again */
    assert(run(0x600)==10 && is(0xb00,"c6050000000001") && run(0x700)==6);
    /* installed: a jump (int3 behind it) or the call, to the stubs; on at start is already in effect */
    assert(image[0x100]==0xe9 && image[0x200]==0xe9 && is(0x205,"cccccccc") && image[0x302]==0xe8 && image[0x307]==0xc3);
    assert(is(0x400,"b806000000") && run(0x400)==6);
    assert(run(0x100)==7 && run(0x200)==2 && run(0x300)==5);
    uint64_t targets[32];
    const unsigned count=runtime_cheats_targets(targets,32);
    int back_a=0, back_b=0, two=0, data=0;
    for (unsigned i=0;i<count;++i) {
        back_a|=targets[i]==0x105; back_b|=targets[i]==0x209; two|=targets[i]==0x20f; data|=targets[i]==0x2000;
    }
    assert(back_a && back_b && two && data);
    runtime_cheats_start(1);
    assert(runtime_cheat_live("a") && runtime_cheat_live("b") && runtime_cheat_live("c") && runtime_cheat_live("c2"));
    assert(runtime_cheat_live("onehit") && runtime_cheat_live("nodof") && runtime_cheat_live("unlock_rewards"));
    assert(!runtime_cheat_live("d") && !runtime_cheat_live("wrong") && !runtime_cheat_live("far"));
    assert(!runtime_cheat_live("half") && !runtime_cheat_set("half",1) && !runtime_cheat_live("pair"));
    assert(!runtime_cheat_live("red") && !runtime_cheat_set("red",1) && is(0x800,"b807000000") && run(0x800)==7);
    assert(!runtime_cheat_live("devmode") && !runtime_cheat_live("unlock_chapters"));
    assert(!runtime_cheat_set("d",1) && run(0x400)==6);
    /* asked for, then taken over at the frame start; the game's code is not written */
    unsigned char before[IMAGE_SIZE];
    memcpy(before,image,IMAGE_SIZE);
    assert(runtime_cheat_set("a",1)==1 && run(0x100)==7);
    runtime_cheats_frame();
    assert(run(0x100)==9);
    set("a",0); assert(run(0x100)==7);
    /* the moved instructions: the rip-relative compare and the conditional jump */
    set("b",0);
    assert(run(0x200)==1);
    image[0x2000]=1; assert(run(0x200)==2);
    image[0x2000]=0; assert(run(0x200)==1);
    set("b",1); assert(run(0x200)==2);
    /* one call, two cheats: dropped while either is on */
    set("c",1); assert(run(0x300)==0);
    set("c2",1); set("c",0); assert(run(0x300)==0);
    set("c2",0); assert(run(0x300)==5);
    image[0x2010]=0; image[0x2000]=0;
    wait_ms(250);
    assert(!memcmp(before,image,0x2000));      /* the code as it was after the install */
    /* the hook's flag */
    assert(!runtime_cheat_onehit);
    set("onehit",1); assert(runtime_cheat_onehit==1);
    set("onehit",0); assert(!runtime_cheat_onehit);
    /* kept bytes: held while on (also against the game), the file's value once when off */
    assert(image[0x2011]==0 && image[0x2010]==0 && image[0x2012]==7);
    image[0x2011]=1; wait_ms(250); assert(image[0x2011]==0);
    set("nodof",0); wait_ms(250); assert(image[0x2011]==1);
    image[0x2011]=5; wait_ms(250); assert(image[0x2011]==5);
    set("unlock_rewards",1); wait_ms(250); assert(image[0x2012]==1);
    set("unlock_rewards",0); wait_ms(250); assert(image[0x2012]==7);
    set("c2",1); wait_ms(250); assert(image[0x2010]==1 && run(0x300)==0);
    set("c2",0); wait_ms(250); assert(image[0x2010]==0 && run(0x300)==5);
    /* developer mode's text: its own switch while developer mode runs */
    assert(runtime_cheat_live("devmode_text"));
    set("devmode_text",0); assert(dev_text==0);
    set("devmode_text",1); assert(dev_text==1);
    puts("cheats live: ok");
    return 0;
}
