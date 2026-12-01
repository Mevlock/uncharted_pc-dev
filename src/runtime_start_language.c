/* Uncharted 3's language manager (ndlib/text/languagemanager.cpp; 1.02 image+0x1acd198, 1.00 +0x193a160), as its own
 * code reads it (its set-up 1.02 0xf30db0 / 1.00 0x5d2060 + 0x5d2360, the same layout in both):
 *   +0      the game's application object; its +0x3998 the system language the console reported
 *           (sceSystemServiceParamGetInt 1).
 *   +8      21 language records, 0x38 apart, in the game's own order (0 English, 1 French, 2 Italian, 3 German,
 *           4 Spanish, ... 18 Greek, 19 Czech, 20 Turkish): +0 the game's language id (= the record's index), +0x10 the
 *           PS4 system language of it, +0x28 its name ("ENGLISH"), +0x30 whether this copy has its text (a bit of the
 *           copy's mask, from the game's table of title ids: every release has its own set).
 *   +0x4a0  the text-language list: the count, then the record index of each row - the rows of the first-start
 *           language list and of the menus' Language list, in that order (the available records).
 * The game's rule from the system language to its language (1.02 0xf31c90, inline in its set-up and menus): the first
 * record with that system language; else French (Canada) 22 -> 1 French, English (United Kingdom) 18 -> 0 English,
 * Chinese (Simplified) 11 -> 13 Chinese; else none.
 * Nothing here is assumed about which rows a copy has or their order: both are read. */
#include "runtime_start_language.h"
#include <string.h>

static uint32_t u32(const uint8_t *p) { uint32_t v; memcpy(&v,p,4); return v; }
static uint64_t u64(const uint8_t *p) { uint64_t v; memcpy(&v,p,8); return v; }

const char *runtime_start_language_read(const uint8_t *mgr, uintptr_t lo, uintptr_t hi, StartLanguageList *out) {
    memset(out,0,sizeof(*out));
    out->id=out->pick=-1;
    const uint64_t app=u64(mgr);
    if (app<0x10000) return "no application object in the language manager";
    for (int i=0;i<START_LANGUAGE_RECORDS;++i) {
        /* each record carries its own index as its id: the game uses the two as one (its set-language, 1.02 0xf31ce0) */
        if (u32(mgr+8+0x38*i)!=(uint32_t)i) return "a language record does not carry its own index";
        if (u32(mgr+0x18+0x38*i)>63) return "a language record's system language is out of range";
        if (mgr[0x38+0x38*i]>1) return "a language record's availability is not 0 or 1";
    }
    const uint32_t rows=u32(mgr+0x4a0);
    if (!rows || rows>START_LANGUAGE_RECORDS) return "the language list's row count is out of range";
    uint32_t last=0;
    for (uint32_t r=0;r<rows;++r) {
        const uint32_t rec=u32(mgr+0x4a4+4*r);
        if (rec>=START_LANGUAGE_RECORDS) return "a row of the language list has no record";
        if (r && rec<=last) return "the language list's rows are not the available records in their order";
        if (!mgr[0x38+0x38*rec]) return "a row of the language list is a language this copy does not have";
        last=rec;
        StartLanguageRow *row=&out->row[r];
        row->record=(int)rec;
        row->system=(int)u32(mgr+0x18+0x38*rec);
        const uint64_t name=u64(mgr+0x30+0x38*rec);
        if (name>=lo && name<hi && hi-name>sizeof(row->name)) {
            const char *s=(const char *)(uintptr_t)name;
            size_t n=0;
            while (n<sizeof(row->name)-1 && ((s[n]>='A' && s[n]<='Z') || s[n]=='_')) ++n;
            if (n && !s[n]) memcpy(row->name,s,n);
        }
    }
    out->rows=(int)rows;
    out->system=(int)*(const volatile int32_t *)(uintptr_t)(app+0x3998);
    for (int i=0;i<START_LANGUAGE_RECORDS && out->id<0;++i)
        if (u32(mgr+0x18+0x38*i)==(uint32_t)out->system) out->id=i;
    if (out->id<0) out->id=out->system==22 ? 1 : out->system==18 ? 0 : out->system==11 ? 13 : -1;
    for (int r=0;r<out->rows;++r) if (out->row[r].record==out->id) out->pick=r;
    return NULL;
}
