/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A whole ATRAC9 wave file (RIFF/WAVE, as in the games' sound banks) to PCM (runtime_at9wave.c). C and C++. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Decodes `wave` (`size` bytes, from "RIFF") to 16-bit mono (several channels are averaged), without the encoder's
 * delay and cut to the sound's own length. Returns the samples (runtime_at9_wave_free) with their count and rate,
 * or NULL when the file is not an ATRAC9 wave or does not decode. Any thread. */
int16_t *runtime_at9_wave_decode(const unsigned char *wave, size_t size, size_t *samples, int *rate);
void runtime_at9_wave_free(int16_t *pcm);

#ifdef __cplusplus
}
#endif
