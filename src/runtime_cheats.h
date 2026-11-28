/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The cheats of the running game (runtime_cheats.c): on at start or switched while it runs, through the same code.
 * C and C++.
 *
 * Names: "health", "ammo", "noreload", "onehit", "grenades", "devmode", "devmode_text", "unlock_chapters",
 * "unlock_rewards" (the launcher's and the in-game menu's cheats without the game's prefix), and the render switches
 * kept the same way: "fullres", "hiresshadow", "nodof" (Uncharted 2 and 3). */
#ifndef RUNTIME_CHEATS_H
#define RUNTIME_CHEATS_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 1: this cheat can be switched in the running game (this game and version, this session). 0: it applies after a
 * restart (unlock_chapters and devmode always), or the game or version has no such cheat, or one of its code sites
 * could not get its stub (the log says which and why). */
int runtime_cheat_live(const char *name);
/* Any thread: asks for the cheat on or off; taken over at the game's next frame start (the debug switches within
 * 100 ms). Returns runtime_cheat_live(name): 0, nothing was done and the change needs a restart. */
int runtime_cheat_set(const char *name, int on);
/* The game's frame start (probe.c game_frame_start, the game's main thread): takes the asked-for cheats over. */
void runtime_cheats_frame(void);

/* bb-probe, while the image is loaded (writable, no game thread yet), right after its relocations: reads the table
 * (run.py --cheats, scripts/cheats.py), checks every site against the image and writes the sites that are only set
 * at start (developer mode). `path` NULL: no cheats. */
void runtime_cheats_load(const char *path, unsigned char *image, uint64_t image_size);
/* bb-probe, after the other load-time passes that read the game's code by its bytes (hooks, patches, the ISA
 * rewrite, the TCB loads) and before the red zone pass: every code site still as the table has it gets its stub (the
 * site becomes a jump or call to it), set to the cheat's state at start. A site in a function that keeps data below
 * rsp (`keeps_red_zone`, NULL: none) stays the game's code: its stub runs outside the image, where the red zone pass
 * does not lower rsp around its memory accesses, so a fault there would overwrite that data; such a cheat stays off. */
void runtime_cheats_install(int (*keeps_red_zone)(uint64_t offset));
/* bb-probe, after the last load-time pass (the red zone pass), the image still writable: a site whose jump a later
 * pass changed loses its stub. A cheat with any part left out or not installed stays off in this session, every part
 * of it (never half on: its boot sites are put back, its installed sites go to the original code). */
void runtime_cheats_check(void);
/* The image addresses the installed stubs jump to or read, for the red zone pass (red_zone_keep_target): at most
 * `room` of them into `out`; the count. */
unsigned runtime_cheats_targets(uint64_t *out, unsigned room);
/* 1 when a cheat of the table needs the frame start (a code site or a hook's flag): bb-probe then hooks it. */
int runtime_cheats_want_frame(void);
/* bb-probe, before the game's code is entered (the image patched and protected): which cheats can be switched while
 * the game runs (the log names them), and the thread that keeps the debug switches. frame_hooked:
 * runtime_cheats_frame is called at every frame start. */
void runtime_cheats_start(int frame_hooked);
/* One Hit Kills of the runtime's own hooks (runtime_onehit.c: Uncharted 1 and 2), read at every attack. */
extern int runtime_cheat_onehit;

#ifdef __cplusplus
}
#endif
#endif
