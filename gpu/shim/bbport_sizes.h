/* SPDX-License-Identifier: GPL-2.0-or-later */
/* bbport: the sizes of the picture chain, one rule for every reader (C and C++): the render size the game is
 * patched to (src/runtime_ultrawide.c, the renderer's movie shader and upscaler), and the fullscreen output size
 * (the window, the ultrawide set-up, the presenter).
 *
 *   render  the game's own targets (BB_RENDER_RES; with the scene upscaled before the post BB_SCENE_SIZE)
 *   output  what the upscaler writes and the presenter's frames are made at (BB_OUTPUT_RES / the screen)
 *   screen  the swapchain: the window's client area (borderless fullscreen: the desktop)
 *
 * Fullscreen is always borderless at the desktop's mode: a fullscreen output size below it (BB_FULLSCREEN_RES) is
 * the size the picture is made at, and the presenter scales it to the screen (aspect kept). No display mode is
 * changed, so Alt+Enter, Alt+Tab and the second monitor stay as smooth as with the desktop's size. */
#pragma once

#include <stdlib.h>

/* "WxH" -> w, h (1 when both are numbers from 1 to 32768). */
static inline int bb_size_parse(const char *text, unsigned *w, unsigned *h) {
    if (!text || !*text) return 0;
    char *end;
    const unsigned long a = strtoul(text, &end, 10);
    if (*end != 'x' && *end != 'X') return 0;
    const unsigned long b = strtoul(end + 1, &end, 10);
    if (!a || !b || a > 32768 || b > 32768) return 0;
    *w = (unsigned)a;
    *h = (unsigned)b;
    return 1;
}

/* The rows the patched height is a multiple of: 4, the game's quarter-size targets (the config's +0x44, height / 4)
 * come out whole, as they do at its own 1080 (270). 720, 900, 1080, 1440, 1600 and 2160 are kept exactly. Before
 * 2026-11-27 it was 8 (a bloom glint at 844 that turned out to be the bright pass's fp16 overflow, aef8b06, not the
 * size): 900 became 896. BB_RENDER_HEIGHT_ALIGN=8 (or 2, 16, 32) gives that rounding back for A/B tests. */
static inline unsigned bb_render_height_align(void) {
    const char *env = getenv("BB_RENDER_HEIGHT_ALIGN");
    const unsigned long a = env && *env ? strtoul(env, NULL, 10) : 4;
    return a == 2 || a == 4 || a == 8 || a == 16 || a == 32 ? (unsigned)a : 4;
}

/* The size the game is patched to for a wanted one: the width a multiple of 16 (the game asserts
 * displaySize.m_w % 16 == 0), the height a multiple of bb_render_height_align(). Every common size is kept exactly
 * (1280x720 .. 5120x2160, 21:9 and 32:9); 1366x768 and 1680x1050 lose a few columns / rows. */
static inline void bb_game_size(unsigned *w, unsigned *h) {
    *w &= ~15u;
    *h -= *h % bb_render_height_align();
}

/* The one rule for how the game's size relates to the output's (review 2026-11-27b window_scaling W1): bb-probe's
 * split of a scaled mode into a smaller scene before the post (probe.c), the scene's own size (runtime_scenesize.c) and
 * the upscaler (vk_temporal_upscaler.cpp) compare the PATCHED sizes, both rounded by bb_game_size. 0: the game at the
 * output size (native: 1366x768 is the game's 1360x768 for both), 1: scaled (the render size below the output's in a
 * dimension, above it in none), -1: neither (larger than the output). Comparing a rounded render size with a raw
 * output size made 1366x768, 1720x720 and 1680x1050 'scaled' on one side and 'native' on the other. */
static inline int bb_render_scaled(unsigned render_w, unsigned render_h, unsigned output_w, unsigned output_h) {
    bb_game_size(&render_w, &render_h);
    bb_game_size(&output_w, &output_h);
    if (render_w == output_w && render_h == output_h) return 0;
    return render_w <= output_w && render_h <= output_h ? 1 : -1;
}

/* The fullscreen output size for a desktop of desktop_w x desktop_h: BB_FULLSCREEN_RES when it is set, at least
 * 640x360 and fits the desktop (each axis), else the desktop itself. 1: a size below the desktop's is used. */
static inline int bb_fullscreen_size(unsigned desktop_w, unsigned desktop_h, unsigned *w, unsigned *h) {
    unsigned fw = 0, fh = 0;
    *w = desktop_w;
    *h = desktop_h;
    if (!bb_size_parse(getenv("BB_FULLSCREEN_RES"), &fw, &fh) || fw < 640 || fh < 360 || fw > desktop_w ||
        fh > desktop_h || (fw == desktop_w && fh == desktop_h)) {
        return 0;
    }
    *w = fw;
    *h = fh;
    return 1;
}
