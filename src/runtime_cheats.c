/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The cheats of the running game: on at start (the launcher, BB_CHEATS) or switched while it runs (the in-game menu),
 * through the same code and into the same state.
 *
 * run.py writes the table of the game's cheats (scripts/cheats.py, out/<game>/cheats.txt: every cheat this build has,
 * with the ones that are on) and bb-probe reads it while it loads the image (--cheats). A cheat is made of
 *   code sites   a few whole instructions of the game that the cheat changes. At load, on or off alike, they are
 *                replaced by a jump to a stub near the image. The stub is `jmp [slot]`, and the slot points at one of
 *                two pieces of code in the stub: the original instructions, moved there, or the cheat's. Both end
 *                with a jump back into the game (or leave by the jumps the code has). Nothing of this touches a
 *                register, the flags or the stack;
 *   calls        a call the cheat drops stays a call (its return address stays in the game's code): it is aimed at a
 *                stub `jmp [slot]` whose slot points at the function or at a `ret`;
 *   kept bytes   Naughty Dog's debug-menu switches, bytes in the game's data the game may set back: a thread writes
 *                them every 100 ms while the cheat is on, and their value from the file once when it goes off;
 *   a flag       of one of the runtime's own hooks (One Hit Kills in Uncharted 1 and 2, runtime_onehit.c);
 *   boot sites   code that is only set at start (developer mode), written while the image loads.
 *
 * Switching a cheat is a write of its slots (pointers, data): the game's code is never written while it runs, and a
 * thread that is inside one piece of a stub finishes it. While the game runs a change is only asked for
 * (runtime_cheat_set, any thread); the game's main thread takes it over at its next frame start
 * (runtime_cheats_frame), the kept bytes follow within 100 ms.
 *
 * Order at load (probe.c): the table is read and the boot sites written right after the image's relocations, as the
 * patch file of earlier releases was. The stubs are installed after every other load-time pass that reads the game's
 * code by its bytes (the hooks, the patches, the ISA rewrite, the TCB loads), each only where the site still holds
 * the table's instructions, and before the red zone pass, which is told the addresses the stubs jump to
 * (runtime_cheats_targets) so it leaves an instruction boundary there. What the stubs hold is made and checked
 * against the game files by tools/make_cheat_stubs.py and tools/check_cheat_sites.py. */
#define _GNU_SOURCE
#include "runtime_cheats.h"
#include "runtime.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

#define MAX_CHEATS 20
#define MAX_SITES 40
#define MAX_KEEPS 24
#define MAX_TARGETS 128
#define SITE_BYTES 40
#define STUB_AREA 8192

enum { SITE_STUB, SITE_CALL, SITE_BOOT };
typedef struct {
    int kind;
    uint64_t at;
    unsigned len;
    unsigned char original[SITE_BYTES];
    unsigned char now[SITE_BYTES];   /* SITE_BOOT: its bytes when on; else what the site holds once installed */
    char *off_code, *on_code;        /* SITE_STUB: the table's code (hex with [address] distances) */
    unsigned owners;                 /* the cheats it belongs to (bit n: cheats[n]): on while any of them is */
    uintptr_t *slot;                 /* where the stub goes on: off_path or on_path */
    uintptr_t off_path, on_path;
    int installed;
    const char *why;                 /* why not */
} Site;
typedef struct {
    uint64_t at;
    unsigned char value, original;   /* while on; the game's own value when it went on (written once when it goes off) */
    unsigned owners;
    int state;
} Keep;
typedef struct {
    char name[24];
    int wanted;                      /* asked for (any thread) */
    int applied;                     /* in effect (the take-over) */
    int flag;                        /* a hook's flag */
    int code, boot, keeps;           /* how many parts of each kind */
    int live;
    const char *why;
    const char *broken;              /* a part of it is not in this session: the cheat stays off (all its parts) */
} Cheat;

static unsigned char *image;
static uint64_t image_size;
static Cheat cheats[MAX_CHEATS];
static Site sites[MAX_SITES];
static Keep keeps[MAX_KEEPS];
static unsigned ncheats, nsites, nkeeps;
static unsigned char *stubs;         /* near the image */
static size_t stubs_used;
static uint64_t targets[MAX_TARGETS]; /* image addresses the stubs jump to or read */
static unsigned ntargets;
static int started, frame_hook;
static int pending;                  /* a cheat's `wanted` changed */
static int dev_text_wanted=-1;       /* developer mode's text: 1 shown, 0 hidden, -1 nothing asked */
static pthread_mutex_t take_lock=PTHREAD_MUTEX_INITIALIZER;
int runtime_cheat_onehit;

static Cheat *find(const char *name) {
    for (unsigned i=0;i<ncheats;++i) if (!strcmp(cheats[i].name,name)) return &cheats[i];
    return NULL;
}
static Cheat *cheat_named(const char *name) {
    Cheat *c=find(name);
    if (c || ncheats==MAX_CHEATS || strlen(name)>=sizeof(c->name)) return c;
    c=&cheats[ncheats++];
    memset(c,0,sizeof(*c));
    strcpy(c->name,name);
    return c;
}
static unsigned bit_of(const Cheat *c) { return 1u<<(unsigned)(c-cheats); }
static int owner_on(unsigned owners) {
    for (unsigned i=0;i<ncheats;++i) if ((owners>>i&1) && __atomic_load_n(&cheats[i].applied,__ATOMIC_RELAXED)) return 1;
    return 0;
}
static int in_image(uint64_t at, uint64_t bytes) { return at<image_size && bytes<=image_size-at; }

/* A cheat with a part left out (its code not as the table has it, another cheat's code, no room) or not installed
 * would be half on: one site of a pair (a count up without its count down) can break the game's logic. It stays off
 * for this session, every part of it: not applied, its installed sites at their original code, its boot sites put
 * back while the image is still being loaded (`image_writable`), its kept switches and its hook's flag off. */
static void break_cheat(Cheat *c, const char *why, int image_writable) {
    if (c->broken) return;
    c->broken=why;
    const int was_on=c->applied;
    c->wanted=c->applied=0;
    const unsigned bit=bit_of(c);
    for (unsigned i=0;i<nsites;++i) {
        Site *s=&sites[i];
        if (!(s->owners&bit)) continue;
        if (s->kind==SITE_BOOT) {
            if (s->installed && image_writable && !owner_on(s->owners) && !memcmp(image+s->at,s->now,s->len)) {
                memcpy(image+s->at,s->original,s->len);
                s->installed=0;
            }
        } else if (s->installed) {
            __atomic_store_n(s->slot,owner_on(s->owners) ? s->on_path : s->off_path,__ATOMIC_SEQ_CST);
        }
    }
    if (c->flag && !strcmp(c->name,"onehit")) __atomic_store_n(&runtime_cheat_onehit,0,__ATOMIC_SEQ_CST);
    printf("Cheats: %s stays off in this session (%s)%s\n",c->name,why,was_on ? ", though it was asked for" : "");
}

static int hex_digit(char c) {
    return c>='0' && c<='9' ? c-'0' : c>='a' && c<='f' ? c-'a'+10 : c>='A' && c<='F' ? c-'A'+10 : -1;
}
/* Hex text to bytes; the count, 0 when it is not hex or too long. */
static unsigned hex_bytes(const char *text, unsigned char *out, unsigned room) {
    const size_t digits=strlen(text);
    if (!digits || digits%2 || digits/2>room) return 0;
    for (size_t i=0;i<digits/2;++i) {
        const int high=hex_digit(text[2*i]), low=hex_digit(text[2*i+1]);
        if (high<0 || low<0) return 0;
        out[i]=(unsigned char)(high<<4|low);
    }
    return (unsigned)(digits/2);
}

/* ---- The stubs ---- */

/* The table's code as it runs at `where` (at most `room` bytes): hex bytes, and "[address]" or "[address:n]" for
 * the 4-byte distance from the end of its instruction (n more bytes of it follow the distance) to that image
 * address. The length, or -1 (not understood, no room, an address out of the image or out of a distance's reach).
 * `write` 0: only measured and checked. Written: the addresses are noted for the red zone pass. */
static int put_code(const char *text, unsigned char *where, int room, int write) {
    int n=0;
    while (*text) {
        if (*text=='[') {
            char *end;
            const uint64_t address=strtoull(text+1,&end,16);
            unsigned long rest=0;
            if (*end==':') rest=strtoul(end+1,&end,10);
            if (*end!=']' || rest>8 || !in_image(address,1) || n+4>room) return -1;
            const int64_t distance=(int64_t)(uintptr_t)(image+address)-(int64_t)(uintptr_t)(where+n+4+rest);
            if (distance!=(int32_t)distance) return -1;
            if (write) {
                const int32_t d=(int32_t)distance;
                memcpy(where+n,&d,4);
                if (ntargets<MAX_TARGETS) targets[ntargets++]=address;
            }
            n+=4;
            text=end+1;
            continue;
        }
        const int high=hex_digit(text[0]), low=high<0 ? -1 : hex_digit(text[1]);
        if (low<0 || n>=room) return -1;
        if (write) where[n]=(unsigned char)(high<<4|low);
        ++n;
        text+=2;
    }
    return n;
}

/* One site's stub, and the site itself rewritten to go there. The image is writable, no game thread runs yet. */
static void install_site(Site *s) {
    unsigned char *at=image+s->at;
    if (memcmp(at,s->original,s->len)) { s->why="another load-time patch changed its code"; return; }
    if (!stubs) stubs=runtime_near_image_alloc(STUB_AREA);
    if (!stubs) { s->why="no memory near the game's code for its stub"; return; }
    /* the slot, then the entry (jmp [rip+slot]), then the code */
    const size_t used=(stubs_used+7)&~(size_t)7;
    if (used+8+6+1>STUB_AREA) { s->why="no room for its stub"; return; }
    uintptr_t *slot=(uintptr_t *)(void *)(stubs+used);
    unsigned char *entry=stubs+used+8, *code=entry+6;
    const int room=(int)(STUB_AREA-(size_t)(code-stubs));
    uintptr_t off_path, on_path;
    int length;
    if (s->kind==SITE_CALL) {
        /* off: the function the call went to; on: a ret */
        int32_t rel;
        memcpy(&rel,s->original+1,4);
        const uint64_t function=s->at+5+(uint64_t)(int64_t)rel;
        if (!in_image(function,1)) { s->why="its call does not go into the game's code"; return; }
        code[0]=0xc3;
        off_path=(uintptr_t)(image+function);
        on_path=(uintptr_t)code;
        length=1;
    } else {
        const int off=put_code(s->off_code,code,room,0);
        const int on=off<=0 ? -1 : put_code(s->on_code,code+off,room-off,0);
        if (off<=0 || on<=0) { s->why="its stub's code does not fit or reach"; return; }
        put_code(s->off_code,code,room,1);
        put_code(s->on_code,code+off,room-off,1);
        off_path=(uintptr_t)code;
        on_path=(uintptr_t)(code+off);
        length=off+on;
    }
    const int64_t distance=(int64_t)(uintptr_t)entry-(int64_t)(uintptr_t)(at+5);
    if (distance!=(int32_t)distance) { s->why="its stub is out of reach of the game's code"; return; }
    if (s->kind==SITE_STUB && ntargets<MAX_TARGETS) targets[ntargets++]=s->at+s->len;   /* where the stub comes back */
    entry[0]=0xff; entry[1]=0x25;
    const int32_t to_slot=(int32_t)((unsigned char *)slot-code);     /* (rip after the entry is `code`) */
    memcpy(entry+2,&to_slot,4);
    *slot=owner_on(s->owners) ? on_path : off_path;
    /* the site: a call or a jump to the entry; the rest of the replaced instructions never runs (int3) */
    const int32_t to_entry=(int32_t)distance;
    memset(s->now,0xcc,s->len);
    s->now[0]=s->kind==SITE_CALL ? 0xe8 : 0xe9;
    memcpy(s->now+1,&to_entry,4);
    memcpy(at,s->now,s->len);
    s->slot=slot; s->off_path=off_path; s->on_path=on_path;
    s->installed=1;
    stubs_used=(size_t)(code-stubs)+(size_t)length;
}

void runtime_cheats_install(int (*keeps_red_zone)(uint64_t offset)) {
    for (unsigned i=0;i<nsites;++i) {
        Site *s=&sites[i];
        if (s->kind==SITE_BOOT) continue;
        /* a call site's stub only calls or returns: no access of its own (review 2026-11-27 guest_patches M8) */
        if (s->kind==SITE_STUB && keeps_red_zone && keeps_red_zone(s->at)) {
            s->why="its code is in a function that keeps data below the stack pointer";
            printf("Cheats: the code site at %#llx is left as it is (%s)\n",(unsigned long long)s->at,s->why);
            continue;
        }
        install_site(s);
        if (!s->installed)
            printf("Cheats: the code site at %#llx is left as it is (%s)\n",(unsigned long long)s->at,s->why);
    }
    for (unsigned i=0;i<nsites;++i)
        if (sites[i].kind!=SITE_BOOT && !sites[i].installed)
            for (unsigned c=0;c<ncheats;++c)
                if (sites[i].owners>>c&1) break_cheat(&cheats[c],sites[i].why,1);
}

/* After the last load-time pass (probe.c, the red zone pass), the image still writable: a site whose jump a later pass
 * changed would run that pass's code, not its stub (none does); its cheats stay off. */
void runtime_cheats_check(void) {
    for (unsigned i=0;i<nsites;++i) {
        Site *s=&sites[i];
        if (s->kind!=SITE_BOOT && s->installed && memcmp(image+s->at,s->now,s->len)) {
            s->installed=0;
            s->why="a load-time pass changed its jump";
            for (unsigned c=0;c<ncheats;++c)
                if (s->owners>>c&1) break_cheat(&cheats[c],s->why,1);
        }
    }
}

unsigned runtime_cheats_targets(uint64_t *out, unsigned room) {
    unsigned n=0;
    for (;n<ntargets && n<room;++n) out[n]=targets[n];
    return n;
}

/* ---- The table ---- */

static Site *add_site(Cheat *c, int kind, uint64_t at, const unsigned char *original, unsigned len) {
    for (unsigned i=0;i<nsites;++i) {
        Site *s=&sites[i];
        if (at>=s->at+s->len || s->at>=at+len) continue;
        /* two cheats with the same call (Uncharted 1: the clip is the ammo): it is dropped while either is on */
        if (kind==SITE_CALL && s->kind==kind && s->at==at && !memcmp(s->original,original,len)) {
            s->owners|=bit_of(c);
            return s;
        }
        printf("Cheats: %s: its code at %#llx overlaps another cheat's; left out\n",c->name,(unsigned long long)at);
        return NULL;
    }
    if (nsites==MAX_SITES) { printf("Cheats: %s: the table is full; a part is left out\n",c->name); return NULL; }
    if (!in_image(at,len) || memcmp(image+at,original,len)) {
        printf("Cheats: %s: unexpected code at %#llx; that part is left out\n",c->name,(unsigned long long)at);
        return NULL;
    }
    Site *s=&sites[nsites++];
    memset(s,0,sizeof(*s));
    s->kind=kind; s->at=at; s->len=len; s->owners=bit_of(c);
    memcpy(s->original,original,len);
    return s;
}
static char *copy_text(const char *text) {
    char *copy=malloc(strlen(text)+1);
    if (copy) strcpy(copy,text);
    return copy;
}

void runtime_cheats_load(const char *path, unsigned char *base, uint64_t size) {
    image=base; image_size=size;
    FILE *f=path ? fopen(path,"rb") : NULL;
    if (!f) {
        if (path) printf("Cheats: the table %s could not be read: no cheats\n",path);
        return;
    }
    char line[1024];
    while (fgets(line,sizeof(line),f)) {
        char *word[8];
        int words=0;
        for (char *w=strtok(line," \t\r\n"); w && words<8; w=strtok(NULL," \t\r\n")) word[words++]=w;
        if (words<2 || word[0][0]=='#') continue;
        const char *kind=word[0];
        if (!strcmp(kind,"on")) {
            Cheat *c=find(word[1]);
            if (c && !c->broken) c->wanted=c->applied=1;
            else if (c) printf("Cheats: %s: not applied (%s)\n",word[1],c->broken);
            else printf("Cheats: %s is not in this game's table; not applied\n",word[1]);
            continue;
        }
        Cheat *c=cheat_named(word[1]);
        if (!c) { printf("Cheats: %s: the table is full; left out\n",word[1]); continue; }
        if (!strcmp(kind,"flag")) { c->flag=1; continue; }
        const uint64_t at=words>=3 ? strtoull(word[2],NULL,16) : 0;
        if (!strcmp(kind,"keep") && words==4) {
            if (nkeeps==MAX_KEEPS || !in_image(at,1)) {
                printf("Cheats: %s: switch %#llx left out\n",c->name,(unsigned long long)at);
                break_cheat(c,"a switch of it is left out",1);
                continue;
            }
            Keep *k=&keeps[nkeeps++];
            k->at=at; k->value=(unsigned char)strtoul(word[3],NULL,0); k->original=image[at];
            k->owners=bit_of(c); k->state=0;
            ++c->keeps;
            continue;
        }
        unsigned char original[SITE_BYTES], on[SITE_BYTES];
        const unsigned len=words>=4 ? hex_bytes(word[3],original,sizeof(original)) : 0;
        Site *s;
        if (!strcmp(kind,"stub") && words==6 && len>=5) {
            if (!(s=add_site(c,SITE_STUB,at,original,len))) { break_cheat(c,"a part of its code is left out",1); continue; }
            s->off_code=copy_text(word[4]); s->on_code=copy_text(word[5]);
            if (!s->off_code || !s->on_code) {
                free(s->off_code); free(s->on_code);
                --nsites;
                break_cheat(c,"no memory for a part of it",1);
                continue;
            }
            ++c->code;
        } else if (!strcmp(kind,"call") && words==4 && len==5 && original[0]==0xe8) {
            if ((s=add_site(c,SITE_CALL,at,original,len))) ++c->code;   /* (a call two cheats share counts for each) */
            else break_cheat(c,"a part of its code is left out",1);
        } else if (!strcmp(kind,"boot") && words==5 && len && hex_bytes(word[4],on,sizeof(on))==len) {
            if (!(s=add_site(c,SITE_BOOT,at,original,len))) { break_cheat(c,"a part of its code is left out",1); continue; }
            memcpy(s->now,on,len);
            ++c->boot;
        } else {
            printf("Cheats: a line of the table is not understood (%s %s)\n",kind,c->name);
            break_cheat(c,"a line of it is not understood",1);
        }
    }
    fclose(f);
    /* The boot sites of the cheats on at start, into the image as it is loaded. */
    for (unsigned i=0;i<nsites;++i) {
        Site *s=&sites[i];
        if (s->kind==SITE_BOOT && owner_on(s->owners)) { memcpy(image+s->at,s->now,s->len); s->installed=1; }
    }
    for (unsigned i=0;i<ncheats;++i)
        if (cheats[i].flag && !strcmp(cheats[i].name,"onehit")) runtime_cheat_onehit=cheats[i].applied;
}

int runtime_cheats_want_frame(void) {
    for (unsigned i=0;i<ncheats;++i) if (cheats[i].code || cheats[i].flag) return 1;
    return 0;
}

/* ---- The take-over ---- */

/* The asked-for state becomes the state in effect: the game's main thread at its frame start, or (no frame start
 * found: only the kept switches change then) the keep thread. */
static void take_over(void) {
    pthread_mutex_lock(&take_lock);
    __atomic_store_n(&pending,0,__ATOMIC_SEQ_CST);
    unsigned changed=0;
    for (unsigned i=0;i<ncheats;++i) {
        Cheat *c=&cheats[i];
        const int wanted=__atomic_load_n(&c->wanted,__ATOMIC_SEQ_CST);
        if (wanted==c->applied) continue;
        __atomic_store_n(&c->applied,wanted,__ATOMIC_SEQ_CST);
        changed|=1u<<i;
        if (c->flag && !strcmp(c->name,"onehit")) __atomic_store_n(&runtime_cheat_onehit,wanted,__ATOMIC_SEQ_CST);
    }
    /* the code sites: where their stubs go on (a pointer; the game's code is not written) */
    for (unsigned i=0;i<nsites && changed;++i) {
        Site *s=&sites[i];
        if (s->kind==SITE_BOOT || !s->installed) continue;
        __atomic_store_n(s->slot,owner_on(s->owners) ? s->on_path : s->off_path,__ATOMIC_SEQ_CST);
    }
    for (unsigned i=0;i<ncheats;++i) {
        const Cheat *c=&cheats[i];
        if (changed>>i&1)
            printf("Cheats: %s %s (live, %d code sites, %d kept switches%s)\n",c->name,c->applied ? "on" : "off",c->code,
                   c->keeps,c->flag ? ", the runtime's hook" : "");
    }
    const int text=__atomic_exchange_n(&dev_text_wanted,-1,__ATOMIC_SEQ_CST);
    if (text>=0) runtime_dev_text_set(text);
    if (changed || text>=0) fflush(stdout);
    pthread_mutex_unlock(&take_lock);
}

void runtime_cheats_frame(void) {
    if (__atomic_load_n(&pending,__ATOMIC_RELAXED)) take_over();
}

/* The debug switches: the game's own code may set them back (a level load, its menus), so they are written again
 * every 100 ms while their cheat is on; once to the file's value when it goes off. */
static void *keep_thread(void *argument) {
    (void)argument;
    for (;;) {
        if (!frame_hook && __atomic_load_n(&pending,__ATOMIC_RELAXED)) take_over();
        for (unsigned i=0;i<nkeeps;++i) {
            Keep *k=&keeps[i];
            volatile unsigned char *at=image+k->at;
            if (owner_on(k->owners)) {
                if (!k->state) k->original=*at;   /* (the game's own value now: it may have set it since the load) */
                if (*at!=k->value) *at=k->value;
                k->state=1;
            } else if (k->state) {
                *at=k->original;
                k->state=0;
            }
        }
#ifdef _WIN32
        Sleep(100);
#else
        nanosleep(&(struct timespec){0,100000000},NULL);
#endif
    }
    return NULL;
}

void runtime_cheats_start(int frame_hooked) {
    if (!image || started) return;
    frame_hook=frame_hooked;
    char live[256]="", later[640]="";
    for (unsigned i=0;i<ncheats;++i) {
        Cheat *c=&cheats[i];
        c->why=c->broken;   /* (a part of it not in this session: off, the reason) */
        if (!c->why && !c->code && !c->boot && !c->keeps && !c->flag) c->why="no part of it is in this version of the game";
        else if (!c->why && c->boot) c->why="it is set when the game starts";
        else if (!c->why && (c->code || c->flag) && !frame_hook) c->why="the game's frame start was not found";
        for (unsigned k=0;k<nsites && !c->why;++k)
            if ((sites[k].owners>>i&1) && !sites[k].installed) c->why=sites[k].why;
        c->live=!c->why;
        if (c->live) snprintf(live+strlen(live),sizeof(live)-strlen(live),"%s%s",*live ? ", " : "",c->name);
        else snprintf(later+strlen(later),sizeof(later)-strlen(later),"%s%s (%s)",*later ? "; " : "",c->name,c->why);
        if (c->applied) printf("Cheats: %s on (at start: %d code sites, %d kept switches%s)\n",c->name,c->code+c->boot,
                               c->keeps,c->flag ? ", the runtime's hook" : "");
    }
    if (ncheats) printf("Cheats: switched while playing: %s; not in this session: %s\n",*live ? live : "none",*later ? later : "none");
    __atomic_store_n(&started,1,__ATOMIC_RELEASE);
    if (nkeeps) {
        pthread_t thread;
        if (pthread_create(&thread,NULL,keep_thread,NULL)) printf("Cheats: the thread that keeps the debug switches did not start\n");
        else pthread_detach(thread);
    }
}

/* ---- The menu's side ---- */

/* Developer mode runs in this session (set at start). */
static int dev_mode_on(void) {
    const Cheat *c=find("devmode");
    return c && c->applied;
}

int runtime_cheat_live(const char *name) {
    if (!name || !__atomic_load_n(&started,__ATOMIC_ACQUIRE)) return 0;
    /* The debug text of developer mode: its own two-byte switch (runtime_pad.c, F7). Without developer mode in this
     * session there is nothing to change: the choice is the next start's. */
    if (!strcmp(name,"devmode_text")) return !dev_mode_on() || (frame_hook && runtime_dev_text_shown()>=0);
    const Cheat *c=find(name);
    return c && c->live;
}

int runtime_cheat_set(const char *name, int on) {
    if (!runtime_cheat_live(name)) return 0;
    if (!strcmp(name,"devmode_text")) {
        if (dev_mode_on()) {
            __atomic_store_n(&dev_text_wanted,on!=0,__ATOMIC_SEQ_CST);
            __atomic_store_n(&pending,1,__ATOMIC_SEQ_CST);
        }
        return 1;
    }
    __atomic_store_n(&find(name)->wanted,on!=0,__ATOMIC_SEQ_CST);
    __atomic_store_n(&pending,1,__ATOMIC_SEQ_CST);
    return 1;
}
