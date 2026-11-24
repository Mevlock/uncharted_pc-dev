/* SPDX-License-Identifier: GPL-2.0-or-later */
/* bbport: where in the frame each upscaler takes the picture when the render resolution is smaller than the output
 * (Quality .. Performance): the one rule, read by bb-probe before the game's size is patched (probe.c) and by the
 * renderer for the switches in the in-game menu (TemporalUpscaler::BeforePostWanted). C and C++.
 *
 * Before the post-processing: the game is patched to the OUTPUT size and only the scene's passes are drawn smaller.
 * After it: the game itself is patched to the RENDER size and the finished frame is upscaled. The patch is made once,
 * at start, so the order cannot change while the game runs: a switch to an upscaler of the other order applies after
 * a restart (BbSettings::SelectUpscaler). */
#pragma once

#include <stdlib.h>
#include <string.h>

/* `upscaler`: BB_UPSCALER's / bbport.ini's name (off, fsr3, fsr4, fsr411, taa, dlss, xess). Nonzero: before the
 * post-processing. BB_SCALED_BEFORE_POST=0 / 1: after / before it for every upscaler; unset: before it for FSR 3.1 / FSR 4, after it for the others. */
static inline int bb_scaled_before_post(const char *upscaler) {
    const char *forced = getenv("BB_SCALED_BEFORE_POST");
    if (forced && forced[0]) {
        return forced[0] == '1';
    }
    /* FSR quality fix 1 (2026-11-22): unset = by upscaler. FSR 3.1 and FSR 4 take the scene before the game's
     * motion blur, depth of field, bloom and tone map (AMD's integration guide); the others keep the old order. */
    return upscaler && (!strcmp(upscaler, "fsr3") || !strcmp(upscaler, "fsr4") || !strcmp(upscaler, "fsr411"));
}
