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
 * restart (unlock_chapters and devmode always; a code site the runtime's own load-time rewrites moved; a game or
 * version without the cheat). */
int runtime_cheat_live(const char *name);
/* Any thread: asks for the cheat on or off; taken over at the game's next frame start (the debug switches within
 * 100 ms). Returns runtime_cheat_live(name): 0, nothing was done and the change needs a restart. */
int runtime_cheat_set(const char *name, int on);
/* The game's frame start (probe.c game_frame_start, the game's main thread): takes the asked-for cheats over. */
void runtime_cheats_frame(void);

/* bb-probe, while the image is loaded (writable, no game thread yet, before the load-time rewrites of its code):
 * reads the table (run.py --cheats, scripts/cheats.py), checks every site and sets the cheats that are on at start.
 * `path` NULL: no cheats. */
void runtime_cheats_load(const char *path, unsigned char *image, uint64_t image_size);
/* 1 when a cheat of the table needs the frame start (a code site or a hook's flag): bb-probe then hooks it. */
int runtime_cheats_want_frame(void);
/* bb-probe, before the game's code is entered (the image patched and protected): finds which cheats can be switched
 * while the game runs and starts the thread that keeps the debug switches. frame_hooked: runtime_cheats_frame is
 * called at every frame start. */
void runtime_cheats_start(int frame_hooked);
/* One Hit Kills of the runtime's own hooks (runtime_onehit.c: Uncharted 1 and 2), read at every attack. */
extern int runtime_cheat_onehit;

#ifdef __cplusplus
}
#endif
#endif
