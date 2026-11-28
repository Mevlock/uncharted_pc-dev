/* bbport_sizes.h: the patched size rule and the scaled / native decision bb-probe, the scene size and the upscaler share
 * (review 2026-11-27b window_scaling W1). */
#include <assert.h>
#include <stdio.h>
#include "gpu/shim/bbport_sizes.h"

int main(void) {
    unsigned w = 1366, h = 768;
    bb_game_size(&w, &h);
    assert(w == 1360 && h == 768);
    w = 1680, h = 1050;
    bb_game_size(&w, &h);
    assert(w == 1680 && h == 1048);
    /* native: the same patched size, raw sizes equal or not */
    assert(bb_render_scaled(1920, 1080, 1920, 1080) == 0);
    assert(bb_render_scaled(1366, 768, 1366, 768) == 0);
    assert(bb_render_scaled(1360, 768, 1366, 768) == 0); /* the game's 1360 for a 1366 output: native, not scaled */
    assert(bb_render_scaled(1680, 1048, 1680, 1050) == 0);
    /* scaled: Quality .. Performance at even and rounded outputs */
    assert(bb_render_scaled(1280, 720, 1920, 1080) == 1);
    assert(bb_render_scaled(1696, 960, 2560, 1440) == 1);
    assert(bb_render_scaled(910, 512, 1366, 768) == 1);
    assert(bb_render_scaled(1120, 700, 1680, 1050) == 1);
    /* one dimension smaller, none larger */
    assert(bb_render_scaled(1920, 1000, 1920, 1080) == 1);
    /* larger than the output (supersampling) */
    assert(bb_render_scaled(2880, 1620, 1920, 1080) == -1);
    assert(bb_render_scaled(2000, 1000, 1920, 1080) == -1);
    puts("sizes test: ok");
    return 0;
}
