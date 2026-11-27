/* BB_START_CONTINUE=1 (gpu/shim/bbport_start.cpp): the title's Continue, the game's own, run on the game's thread
 * from the menu manager's frame hook (runtime_checkpoint.c) once the title is up. */
#include "runtime.h"
#include <stdint.h>

int runtime_start_continue(int game, int code, uint64_t image, const char **why) {
    (void)game; (void)code; (void)image;
    *why="the title's Continue is not located for this game yet";
    return -1;
}
