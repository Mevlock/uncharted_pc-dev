/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The cheats of the running game: on at start (the launcher, BB_CHEATS) or switched while it runs (the in-game menu),
 * through the same code and into the same state.
 *
 * run.py writes the table of the game's cheats (scripts/cheats.py, out/<game>/cheats.txt: every cheat this build has,
 * with the ones that are on) and bb-probe reads it while it loads the image (--cheats). A cheat is made of
 *   code sites   bytes of the game's code in two forms, off and on;
 *   kept bytes   Naughty Dog's debug-menu switches, bytes in the game's data the game may set back: a thread writes
 *                them every 100 ms while the cheat is on, and their value from the file once when it goes off;
 *   a flag       of one of the runtime's own hooks (One Hit Kills in Uncharted 1 and 2, runtime_onehit.c).
 *
 * At start the image is still writable and no game thread runs: the sites of the cheats that are on are written
 * before the load-time rewrites of the code (the red zone thunks, the ISA rewrite, the hooks), as the patch file of
 * earlier releases was, so those passes read the code the game will run.
 *
 * While the game runs (runtime_cheat_set, any thread) a change is only asked for; the game's main thread takes it over
 * at its next frame start (runtime_cheats_frame). Its other threads run on meanwhile, so a site changes in a way no
 * thread can see half of:
 *   - the changed bytes lie in one aligned unit of 1, 2, 4 or 8 bytes: one locked compare-and-swap of that unit;
 *   - else through a gate: the site's first two bytes become a jump to itself (one locked write; a thread that
 *     arrives spins there), every core is made to drop what it had fetched, the rest of the site is written, and one
 *     more locked write puts the new first two bytes in place.
 * Both need what scripts/cheats.py's forms are made for (tools/check_cheat_sites.py checks it against the game
 * files): a thread stands at a site's first byte or past its end, never at a boundary inside it unless both forms
 * have the same instruction there.
 *
 * A site is switched only while its bytes are one of its two forms and the code its forms jump to is where the table
 * says: the load-time rewrites move instructions into thunks, and they keep a jump's target in place only for the
 * jumps they saw (the form the site had at start). Otherwise the cheat applies after a restart, and
 * runtime_cheat_live says so. */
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
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif
#endif

#define MAX_CHEATS 20
#define MAX_SITES 40
#define MAX_KEEPS 24
#define MAX_TARGETS 2
#define SITE_BYTES 40
#define THUNK_BYTES 24

typedef struct { uint64_t at; unsigned char bytes[8]; } Target;
typedef struct {
    uint64_t at;
    unsigned len;
    unsigned char off[SITE_BYTES], on[SITE_BYTES];
    unsigned owners;                 /* the cheats it belongs to (bit n: cheats[n]): on while any of them is */
    int boot;                        /* set at start only */
    int state;                       /* the form in the image: 0 off, 1 on */
    int live;                        /* can change while the game runs (runtime_cheats_start) */
    const char *why;                 /* why not */
    Target targets[MAX_TARGETS];
    unsigned ntargets;
} Site;
typedef struct {
    uint64_t at;
    unsigned char value, original;   /* while on; as the file has it (written once when it goes off) */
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
} Cheat;

static unsigned char *image;
static uint64_t image_size;
static Cheat cheats[MAX_CHEATS];
static Site sites[MAX_SITES];
static Keep keeps[MAX_KEEPS];
static unsigned ncheats, nsites, nkeeps;
static unsigned char *thunks;        /* the detours' code, near the image */
static size_t thunks_used;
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

/* Hex text to bytes; the count, 0 when it is not hex or too long. */
static unsigned hex_bytes(const char *text, unsigned char *out, unsigned room) {
    const size_t digits=strlen(text);
    if (!digits || digits%2 || digits/2>room) return 0;
    for (size_t i=0;i<digits/2;++i) {
        unsigned value;
        if (sscanf(text+2*i,"%2x",&value)!=1) return 0;
        out[i]=(unsigned char)value;
    }
    return (unsigned)(digits/2);
}
static int in_image(uint64_t at, uint64_t bytes) { return at<image_size && bytes<=image_size-at; }

/* "address:bytes" (the 8 bytes the table found there). */
static int parse_target(const char *text, Target *out) {
    char *colon;
    out->at=strtoull(text,&colon,16);
    return *colon==':' && hex_bytes(colon+1,out->bytes,8)==8 && in_image(out->at,8);
}

/* ---- Changing code under running threads ---- */

typedef uint16_t __attribute__((may_alias)) code16;
typedef uint32_t __attribute__((may_alias)) code32;
typedef uint64_t __attribute__((may_alias)) code64;

/* The aligned unit of 1, 2, 4 or 8 bytes that holds every byte in which the two forms differ: its start and size
 * (0: none). a, b: the first changed byte and the one past the last. */
static unsigned change_unit(const unsigned char *at, unsigned a, unsigned b, unsigned char **start) {
    for (unsigned size=1; size<=8; size*=2) {
        unsigned char *unit=(unsigned char *)((uintptr_t)(at+a)&~(uintptr_t)(size-1));
        if (at+b<=unit+size) { *start=unit; return size; }
    }
    return 0;
}
static int changed_span(const unsigned char *from, const unsigned char *to, unsigned len, unsigned *a, unsigned *b) {
    *a=0; *b=len;
    while (*a<len && from[*a]==to[*a]) ++*a;
    if (*a==len) return 0;
    while (from[*b-1]==to[*b-1]) --*b;
    return 1;
}
/* Whether a site at `at` can change between these forms while the game runs: in one unit, or through the gate (its
 * two bytes in one cache line: a locked write across two is not one write). */
static int switchable(const unsigned char *at, const unsigned char *from, const unsigned char *to, unsigned len) {
    unsigned a, b;
    unsigned char *unit;
    if (!changed_span(from,to,len,&a,&b) || change_unit(at,a,b,&unit)) return 1;
    return len>=2 && ((uintptr_t)at&63)!=63;
}
/* Every core drops what it has fetched and decoded of the code (an interrupt on each): after the gate is in place,
 * none still holds the site's old first bytes while its other bytes change. */
static void serialize_cores(void) {
#ifdef _WIN32
    FlushProcessWriteBuffers();
#elif defined(__linux__) && defined(SYS_membarrier)
    syscall(SYS_membarrier,1 /* MEMBARRIER_CMD_GLOBAL */,0,0);
#endif
}
/* The pages of [lo, hi) writable and still executable (the game's threads run in them), then as they were. */
#ifdef _WIN32
typedef DWORD Protection;
static int code_writable(unsigned char *lo, unsigned char *hi, Protection *old) {
    return VirtualProtect(lo,(size_t)(hi-lo),PAGE_EXECUTE_READWRITE,old)!=0;
}
static void code_protected(unsigned char *lo, unsigned char *hi, Protection old) {
    DWORD ignored;
    VirtualProtect(lo,(size_t)(hi-lo),old,&ignored);
    FlushInstructionCache(GetCurrentProcess(),lo,(size_t)(hi-lo));
}
#else
typedef int Protection;
static int code_pages(unsigned char *lo, unsigned char *hi, int protection) {
    const uintptr_t page=(uintptr_t)sysconf(_SC_PAGESIZE), start=(uintptr_t)lo&~(page-1);
    return mprotect((void *)start,(size_t)((uintptr_t)hi-start),protection)==0;
}
static int code_writable(unsigned char *lo, unsigned char *hi, Protection *old) {
    *old=PROT_READ|PROT_EXEC;   /* the image's code */
    return code_pages(lo,hi,PROT_READ|PROT_WRITE|PROT_EXEC);
}
static void code_protected(unsigned char *lo, unsigned char *hi, Protection old) { code_pages(lo,hi,old); }
#endif

/* The site at `at` from one form to the other while the game's threads run. 0 done; -1 the site holds neither form,
 * or cannot be changed safely (nothing written). */
static int code_switch(unsigned char *at, const unsigned char *from, const unsigned char *to, unsigned len) {
    unsigned a, b;
    if (memcmp(at,from,len)) return -1;
    if (!changed_span(from,to,len,&a,&b)) return 0;
    unsigned char *unit=NULL;
    const unsigned size=change_unit(at,a,b,&unit);
    if (!size && (len<2 || ((uintptr_t)at&63)==63)) return -1;
    unsigned char *lo=at, *hi=at+len;
    if (size) { lo=unit; hi=unit+size; }
    Protection old;
    if (!code_writable(lo,hi,&old)) return -1;
    int done=0;
    if (size) {
        /* the unit as it is (it may reach past the site: those bytes stay), with the changed bytes replaced */
        unsigned char now[8], next[8];
        memcpy(now,unit,size);
        memcpy(next,now,size);
        memcpy(next+(at+a-unit),to+a,b-a);
        if (size==1) { __atomic_store_n(unit,next[0],__ATOMIC_SEQ_CST); done=1; }
        else if (size==2) {
            uint16_t e, n; memcpy(&e,now,2); memcpy(&n,next,2);
            done=__atomic_compare_exchange_n((code16 *)unit,&e,n,0,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST);
        } else if (size==4) {
            uint32_t e, n; memcpy(&e,now,4); memcpy(&n,next,4);
            done=__atomic_compare_exchange_n((code32 *)unit,&e,n,0,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST);
        } else {
            uint64_t e, n; memcpy(&e,now,8); memcpy(&n,next,8);
            done=__atomic_compare_exchange_n((code64 *)unit,&e,n,0,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST);
        }
        serialize_cores();
    } else {
        /* the gate: jmp to itself (eb fe), each time in one locked write (runtime_code_swap16: the two bytes may
         * sit at an odd address) */
        uint16_t first, last;
        const uint16_t gate=0xfeeb;
        memcpy(&first,from,2); memcpy(&last,to,2);
        if (!runtime_code_swap16(at,first,gate)) {
            serialize_cores();
            memcpy(at+2,to+2,len-2);
            serialize_cores();
            done=!runtime_code_swap16(at,gate,last);
            serialize_cores();
        }
    }
    code_protected(lo,hi,old);
    return done ? 0 : -1;
}

/* ---- The table ---- */

static Site *add_site(Cheat *c, uint64_t at, const unsigned char *off, const unsigned char *on, unsigned len, int boot) {
    for (unsigned i=0;i<nsites;++i) {
        Site *s=&sites[i];
        if (at>=s->at+s->len || s->at>=at+len) continue;
        /* two cheats with the same site (Uncharted 1: the clip is the ammo): it is on while either is */
        if (s->at==at && s->len==len && s->boot==boot && !memcmp(s->off,off,len) && !memcmp(s->on,on,len)) {
            s->owners|=bit_of(c);
            return s;
        }
        printf("Cheats: %s: its code at %#llx overlaps another cheat's; left out\n",c->name,(unsigned long long)at);
        return NULL;
    }
    if (nsites==MAX_SITES) return NULL;
    if (!in_image(at,len) || memcmp(image+at,off,len)) {
        printf("Cheats: %s: unexpected code at %#llx; that part is left out\n",c->name,(unsigned long long)at);
        return NULL;
    }
    Site *s=&sites[nsites++];
    memset(s,0,sizeof(*s));
    s->at=at; s->len=len; s->boot=boot; s->owners=bit_of(c);
    memcpy(s->off,off,len); memcpy(s->on,on,len);
    return s;
}
/* A detour's thunk: `code`, then a jump on to the image's `target`. NULL: no memory near the image. */
static unsigned char *add_thunk(const unsigned char *code, unsigned len, uint64_t target) {
    if (!thunks) thunks=runtime_near_image_alloc(4096);
    if (!thunks || thunks_used+THUNK_BYTES>4096 || len+5>THUNK_BYTES) return NULL;
    unsigned char *t=thunks+thunks_used;
    const int64_t rel=(int64_t)(uintptr_t)(image+target)-(int64_t)(uintptr_t)(t+len+5);
    if (rel!=(int32_t)rel) return NULL;
    const int32_t rel32=(int32_t)rel;
    memcpy(t,code,len);
    t[len]=0xe9; memcpy(t+len+1,&rel32,4);
    thunks_used+=THUNK_BYTES;
    return t;
}
static void set_site(Site *s, int on) {
    memcpy(image+s->at,on ? s->on : s->off,s->len);
    s->state=on;
}
static int owner_on(unsigned owners) {
    for (unsigned i=0;i<ncheats;++i) if ((owners>>i&1) && __atomic_load_n(&cheats[i].applied,__ATOMIC_RELAXED)) return 1;
    return 0;
}

void runtime_cheats_load(const char *path, unsigned char *base, uint64_t size) {
    image=base; image_size=size;
    FILE *f=path ? fopen(path,"rb") : NULL;
    if (!f) {
        if (path) printf("Cheats: the table %s could not be read: no cheats\n",path);
        return;
    }
    char line[512];
    while (fgets(line,sizeof(line),f)) {
        char *word[8];
        int words=0;
        for (char *w=strtok(line," \t\r\n"); w && words<8; w=strtok(NULL," \t\r\n")) word[words++]=w;
        if (words<2 || word[0][0]=='#') continue;
        const char *kind=word[0];
        if (!strcmp(kind,"on")) {
            Cheat *c=find(word[1]);
            if (c) c->wanted=c->applied=1;
            else printf("Cheats: %s is not in this game's table; not applied\n",word[1]);
            continue;
        }
        Cheat *c=cheat_named(word[1]);
        if (!c) { printf("Cheats: %s: the table is full; left out\n",word[1]); continue; }
        if (!strcmp(kind,"flag")) { c->flag=1; continue; }
        const uint64_t at=words>=3 ? strtoull(word[2],NULL,16) : 0;
        if (!strcmp(kind,"keep") && words==4) {
            if (nkeeps==MAX_KEEPS || !in_image(at,1)) { printf("Cheats: %s: switch %#llx left out\n",c->name,(unsigned long long)at); continue; }
            Keep *k=&keeps[nkeeps++];
            k->at=at; k->value=(unsigned char)strtoul(word[3],NULL,0); k->original=image[at];
            k->owners=bit_of(c); k->state=0;
            ++c->keeps;
            continue;
        }
        unsigned char off[SITE_BYTES], on[SITE_BYTES];
        const unsigned len=words>=(!strcmp(kind,"detour") ? 7 : 5) ? hex_bytes(word[3],off,sizeof(off)) : 0;
        const int boot=!strcmp(kind,"boot"), detour=!strcmp(kind,"detour");
        if (!len || hex_bytes(word[4],on,sizeof(on))!=len || (!boot && !detour && strcmp(kind,"code"))) {
            printf("Cheats: a line of the table is not understood (%s %s)\n",kind,c->name);
            continue;
        }
        Target targets[MAX_TARGETS];
        unsigned ntargets=0;
        int ok=1;
        for (int w=detour ? 6 : 5; w<words; ++w) {   /* (a detour's sixth word: its thunk's code) */
            if (ntargets==MAX_TARGETS || !parse_target(word[w],&targets[ntargets])) { ok=0; break; }
            ++ntargets;
        }
        if (detour && ok) {
            /* on: jmp thunk (the table's form has the jump's distance left open) */
            unsigned char code[THUNK_BYTES];
            const unsigned code_len=hex_bytes(word[5],code,sizeof(code)-5);
            unsigned char *thunk=code_len && ntargets==1 && len>=5 && on[0]==0xe9 && in_image(at,len)
                                     ? add_thunk(code,code_len,targets[0].at) : NULL;
            const int64_t rel=thunk ? (int64_t)(uintptr_t)thunk-(int64_t)(uintptr_t)(image+at+5) : 0;
            if (!thunk || rel!=(int32_t)rel) {
                printf("Cheats: %s: no thunk within reach of %#llx; left out\n",c->name,(unsigned long long)at);
                continue;
            }
            const int32_t rel32=(int32_t)rel;
            memcpy(on+1,&rel32,4);
        }
        if (!ok) { printf("Cheats: a line of the table is not understood (%s %s)\n",kind,c->name); continue; }
        Site *s=add_site(c,at,off,on,len,boot);
        if (!s) continue;
        memcpy(s->targets,targets,sizeof(targets[0])*ntargets);
        s->ntargets=ntargets;
        if (boot) ++c->boot; else ++c->code;
    }
    fclose(f);
    /* The ones on at start, into the image as it is loaded. */
    for (unsigned i=0;i<nsites;++i) if (owner_on(sites[i].owners)) set_site(&sites[i],1);
    for (unsigned i=0;i<ncheats;++i) {
        const Cheat *c=&cheats[i];
        if (c->flag && !strcmp(c->name,"onehit")) runtime_cheat_onehit=c->applied;
        if (c->applied) printf("Cheats: %s on (at start: %d code sites, %d kept switches%s)\n",c->name,c->code+c->boot,
                               c->keeps,c->flag ? ", the runtime's hook" : "");
    }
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
    unsigned failed=0;
    for (unsigned i=0;i<nsites && changed;++i) {
        Site *s=&sites[i];
        const int on=owner_on(s->owners);
        if (s->boot || on==s->state) continue;
        unsigned char *at=image+s->at;
        if (s->live && !code_switch(at,on ? s->off : s->on,on ? s->on : s->off,s->len)) s->state=on;
        else failed|=s->owners;
    }
    for (unsigned i=0;i<ncheats;++i) {
        const Cheat *c=&cheats[i];
        if (!(changed>>i&1)) continue;
        if (failed>>i&1)
            printf("Cheats: %s %s: a code site could not be changed while the game runs; it applies after a restart\n",
                   c->name,c->applied ? "on" : "off");
        else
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
    /* What the load-time rewrites left of each site: its bytes and where its forms jump to. */
    for (unsigned i=0;i<nsites;++i) {
        Site *s=&sites[i];
        const unsigned char *at=image+s->at;
        s->why=NULL;
        if (s->boot) s->why="it is set when the game starts";
        else if (memcmp(at,s->state ? s->on : s->off,s->len)) s->why="the runtime moved its code when the game was loaded";
        else if (!switchable(at,s->off,s->on,s->len)) s->why="its code lies across two cache lines";
        for (unsigned t=0;t<s->ntargets && !s->why;++t) {
            const unsigned char *target=image+s->targets[t].at;
            /* as in the file, or the start of a run of instructions the runtime moved (a jump to its thunk) */
            if (memcmp(target,s->targets[t].bytes,8) && target[0]!=0xe9)
                s->why="the runtime moved the code it jumps to when the game was loaded";
        }
        s->live=!s->why;
    }
    char live[256]="", later[512]="";
    for (unsigned i=0;i<ncheats;++i) {
        Cheat *c=&cheats[i];
        c->why=NULL;
        if (!c->code && !c->boot && !c->keeps && !c->flag) c->why="no part of it is in this version of the game";
        else if ((c->code || c->flag) && !frame_hook) c->why="the game's frame start was not found";
        for (unsigned k=0;k<nsites && !c->why;++k) if (sites[k].owners>>i&1) c->why=sites[k].why;
        c->live=!c->why;
        if (c->live) snprintf(live+strlen(live),sizeof(live)-strlen(live),"%s%s",*live ? ", " : "",c->name);
        else snprintf(later+strlen(later),sizeof(later)-strlen(later),"%s%s (%s)",*later ? "; " : "",c->name,c->why);
    }
    if (ncheats) printf("Cheats: switched while playing: %s; after a restart: %s\n",*live ? live : "none",*later ? later : "none");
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
