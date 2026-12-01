/* Uncharted 3's first-start language list: the row for the console's system language, read from a language manager
 * built as the game's set-up builds it (the 21 records in the game's order, the copy's languages by its mask from the
 * game's table of title ids: Europe 0x1cdcff, America 0x30003, Asia 0x2201, Japan 0x101, an unknown title all ones). */
#include "../src/runtime_start_language.c"
#include <assert.h>
#include <stdio.h>

static const char *names[START_LANGUAGE_RECORDS]={"ENGLISH","FRENCH","ITALIAN","GERMAN","SPANISH","DANISH","PORTUGUESE",
    "DUTCH","JAPANESE","KOREAN","FINNISH","NORWEGIAN","SWEDISH","CHINESE","RUSSIAN","POLISH","SAM_SPANISH","BRAZILIAN",
    "GREEK","CZECH","TURKISH"};
static const int systems[START_LANGUAGE_RECORDS]={1,2,5,4,3,14,7,6,0,9,12,15,13,10,8,16,20,17,1,1,19};

static uint8_t app[0x4000];
static uint8_t mgr[0x610];
static char strings[START_LANGUAGE_RECORDS][24];

static void put32(uint8_t *p, uint32_t v) { memcpy(p,&v,4); }
static void put64(uint8_t *p, uint64_t v) { memcpy(p,&v,8); }

static void build(uint32_t mask, int system) {
    memset(mgr,0,sizeof(mgr));
    memset(app,0,sizeof(app));
    put64(mgr,(uint64_t)(uintptr_t)app);
    put32(app+0x3998,(uint32_t)system);
    uint32_t rows=0;
    for (int i=0;i<START_LANGUAGE_RECORDS;++i) {
        strcpy(strings[i],names[i]);
        put32(mgr+8+0x38*i,(uint32_t)i);
        put32(mgr+0x18+0x38*i,(uint32_t)systems[i]);
        put64(mgr+0x30+0x38*i,(uint64_t)(uintptr_t)strings[i]);
        mgr[0x38+0x38*i]=mask>>i&1;
        if (mask>>i&1) put32(mgr+0x4a4+4*rows++,(uint32_t)i);
    }
    put32(mgr+0x4a0,rows);
}

/* the row's name for a system language in a copy; "" no row; NULL the manager was refused */
static const char *pick(uint32_t mask, int system, int *row) {
    static StartLanguageList list;
    build(mask,system);
    const char *why=runtime_start_language_read(mgr,(uintptr_t)strings,(uintptr_t)strings+sizeof(strings)+64,&list);
    if (why) return NULL;
    assert(list.system==system);
    if (row) *row=list.pick;
    return list.pick<0 ? "" : list.row[list.pick].name;
}

#define EU 0x1cdcffu
#define US 0x30003u

int main(void) {
    int row=-9;
    /* the reported bug: Europe, the console in English: row 0 English (the old answer took game id 1 = French) */
    assert(!strcmp(pick(EU,1,&row),"ENGLISH") && row==0);
    assert(!strcmp(pick(EU,18,&row),"ENGLISH") && row==0);      /* English (United Kingdom): the game's fixed rule */
    assert(!strcmp(pick(EU,2,&row),"FRENCH") && row==1);
    assert(!strcmp(pick(EU,22,&row),"FRENCH") && row==1);       /* French (Canada) */
    assert(!strcmp(pick(EU,5,&row),"ITALIAN") && row==2);
    assert(!strcmp(pick(EU,4,&row),"GERMAN") && row==3);
    assert(!strcmp(pick(EU,3,&row),"SPANISH") && row==4);
    assert(!strcmp(pick(EU,14,&row),"DANISH") && row==5);
    assert(!strcmp(pick(EU,7,&row),"PORTUGUESE") && row==6);
    assert(!strcmp(pick(EU,6,&row),"DUTCH") && row==7);
    assert(!strcmp(pick(EU,12,&row),"FINNISH") && row==8);     /* rows are not game ids: Japanese and Korean are not here */
    assert(!strcmp(pick(EU,15,&row),"NORWEGIAN") && row==9);
    assert(!strcmp(pick(EU,13,&row),"SWEDISH") && row==10);
    assert(!strcmp(pick(EU,8,&row),"RUSSIAN") && row==11);
    assert(!strcmp(pick(EU,16,&row),"POLISH") && row==12);
    assert(!strcmp(pick(EU,19,&row),"TURKISH") && row==15);
    /* languages a Europe copy does not have, or the game has none for: no row, nothing answered */
    assert(!strcmp(pick(EU,0,&row),"") && row==-1);             /* Japanese */
    assert(!strcmp(pick(EU,9,&row),""));                        /* Korean */
    assert(!strcmp(pick(EU,10,&row),"") && !strcmp(pick(EU,11,&row),""));   /* Chinese */
    assert(!strcmp(pick(EU,17,&row),"") && !strcmp(pick(EU,20,&row),""));   /* Brazilian, Latin American Spanish */
    assert(!strcmp(pick(EU,21,&row),""));                       /* Arabic: no game language */
    /* America: four rows in another order of ids */
    assert(!strcmp(pick(US,1,&row),"ENGLISH") && row==0);
    assert(!strcmp(pick(US,2,&row),"FRENCH") && row==1);
    assert(!strcmp(pick(US,20,&row),"SAM_SPANISH") && row==2);
    assert(!strcmp(pick(US,17,&row),"BRAZILIAN") && row==3);
    assert(!strcmp(pick(US,4,&row),"") && !strcmp(pick(US,3,&row),"") && !strcmp(pick(US,7,&row),""));
    /* Asia, Japan, an unknown title (every language) */
    assert(!strcmp(pick(0x2201,9,&row),"KOREAN") && row==1);
    assert(!strcmp(pick(0x2201,11,&row),"CHINESE") && row==2);  /* Chinese (Simplified): the fixed rule */
    assert(!strcmp(pick(0x101,0,&row),"JAPANESE") && row==1);
    assert(!strcmp(pick(0x1fffff,19,&row),"TURKISH") && row==20);
    assert(!strcmp(pick(0x1fffff,1,&row),"ENGLISH") && row==0); /* Greek and Czech also hold 1: English comes first */

    /* a manager that does not look as expected is refused */
    StartLanguageList list;
    const uintptr_t lo=(uintptr_t)strings, hi=lo+sizeof(strings)+64;
    build(EU,1); put32(mgr+8+0x38*3,7);
    assert(runtime_start_language_read(mgr,lo,hi,&list));
    build(EU,1); put32(mgr+0x4a0,0);
    assert(runtime_start_language_read(mgr,lo,hi,&list));
    build(EU,1); put32(mgr+0x4a0,22);
    assert(runtime_start_language_read(mgr,lo,hi,&list));
    build(EU,1); put32(mgr+0x4a4+4,0);                           /* rows out of order */
    assert(runtime_start_language_read(mgr,lo,hi,&list));
    build(EU,1); put32(mgr+0x4a4+4*8,8);                         /* a row for a language the copy does not have */
    assert(runtime_start_language_read(mgr,lo,hi,&list));
    build(EU,1); put64(mgr,0);
    assert(runtime_start_language_read(mgr,lo,hi,&list));
    build(EU,1); mgr[0x38]=7;
    assert(runtime_start_language_read(mgr,lo,hi,&list));
    /* a name outside the image is not read; the row still counts */
    build(EU,2); put64(mgr+0x30+0x38,0x1234);
    assert(!runtime_start_language_read(mgr,lo,hi,&list) && list.pick==1 && !list.row[1].name[0]);
    puts("start language tests passed");
    return 0;
}
