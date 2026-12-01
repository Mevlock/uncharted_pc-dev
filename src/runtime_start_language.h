/* Uncharted 3's language manager, read for the first-start language list (runtime_start.c; tests/test_start_language.c). */
#ifndef RUNTIME_START_LANGUAGE_H
#define RUNTIME_START_LANGUAGE_H
#include <stdint.h>

#define START_LANGUAGE_RECORDS 21

typedef struct {
    int record;      /* the row's language record (= the game's language id) */
    int system;      /* the PS4 system language the game gives that record (Greek and Czech have none: the game puts 1) */
    char name[24];   /* the game's own name of it ("ENGLISH", "SAM_SPANISH"); "" when the record has no readable name */
} StartLanguageRow;

typedef struct {
    int rows;                                  /* the list's rows, in the list's order */
    StartLanguageRow row[START_LANGUAGE_RECORDS];
    int system;                                /* the system language the game read from the console */
    int id;                                    /* the game's language id for it, by the game's own rule; -1: none */
    int pick;                                  /* the row with that language; -1: this copy's list has none */
} StartLanguageList;

/* Reads the language manager at `mgr` (0x610 bytes of it): the rows of its text-language list and the row the game's
 * own rule gives the console's system language. [lo,hi): where a record's name may point (the game's image).
 * NULL: read; else why the manager does not look as the port knows it (nothing is to be answered then). */
const char *runtime_start_language_read(const uint8_t *mgr, uintptr_t lo, uintptr_t hi, StartLanguageList *out);
#endif
