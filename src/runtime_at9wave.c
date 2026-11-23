/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A whole ATRAC9 wave file to PCM, for the port's own use of the games' sound files (the in-game menu's sounds,
 * gpu/shim/bbport_menusound.cpp): the RIFF/WAVE form Sony's tools write ("fmt " WAVE_FORMAT_EXTENSIBLE with the
 * ATRAC9 config data after the format's GUID, "fact" with the sample count and the encoder's delay, "data" with the
 * superframes), decoded with LibAtrac9 (MIT, third_party/LibAtrac9) as the games' own streams are (runtime_ajm.c). */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "third_party/LibAtrac9/C/src/libatrac9.h"
#include "runtime_at9wave.h"

static uint32_t le32(const unsigned char *p) {
    return (uint32_t)p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}

int16_t *runtime_at9_wave_decode(const unsigned char *wave, size_t size, size_t *samples, int *rate) {
    if (!wave || size<12 || memcmp(wave,"RIFF",4) || memcmp(wave+8,"WAVE",4)) return NULL;
    const unsigned char *fmt=NULL, *fact=NULL, *data=NULL;
    size_t fmt_size=0, fact_size=0, data_size=0;
    /* (the chunks; a size past the end is cut to what is there) */
    for (size_t at=12; at+8<=size; ) {
        size_t chunk=le32(wave+at+4);
        if (chunk>size-at-8) chunk=size-at-8;
        if (!memcmp(wave+at,"fmt ",4)) { fmt=wave+at+8; fmt_size=chunk; }
        else if (!memcmp(wave+at,"fact",4)) { fact=wave+at+8; fact_size=chunk; }
        else if (!memcmp(wave+at,"data",4)) { data=wave+at+8; data_size=chunk; }
        at+=8+chunk+(chunk&1);
    }
    /* WAVEFORMATEXTENSIBLE (40 bytes), the version (4), the config data (4). */
    if (!fmt || fmt_size<48 || !data || fmt[0]!=0xfe || fmt[1]!=0xff) return NULL;
    unsigned char config[ATRAC9_CONFIG_DATA_SIZE];
    memcpy(config,fmt+44,sizeof(config));
    void *handle=Atrac9GetHandle();
    if (!handle) return NULL;
    Atrac9CodecInfo info;
    memset(&info,0,sizeof(info));
    if (Atrac9InitDecoder(handle,config) || Atrac9GetCodecInfo(handle,&info) || info.channels<1 || info.channels>8 ||
        info.frameSamples<1 || info.frameSamples>4096 || info.superframeSize<1 || info.framesInSuperframe<1) {
        Atrac9ReleaseHandle(handle);
        return NULL;
    }
    const size_t frames=data_size/(size_t)info.superframeSize*(size_t)info.framesInSuperframe;
    const size_t decoded_max=frames*(size_t)info.frameSamples;
    /* "fact": the samples the sound has, and the encoder's delay before them (both forms of the chunk hold it last). */
    size_t total=decoded_max, delay=0;
    if (fact && fact_size>=12) { total=le32(fact); delay=le32(fact+8); }
    else if (fact && fact_size>=4) total=le32(fact);
    if (delay>decoded_max) delay=decoded_max;
    if (total>decoded_max-delay) total=decoded_max-delay;
    int16_t *frame=malloc(sizeof(int16_t)*(size_t)info.frameSamples*(size_t)info.channels);
    int16_t *out=malloc(sizeof(int16_t)*(total ? total : 1));
    if (!frame || !out || !total) {
        free(frame); free(out); Atrac9ReleaseHandle(handle);
        return NULL;
    }
    /* Superframe by superframe (the data holds whole ones): its frames follow each other, each as long as the
     * decoder says it used, and the rest of the superframe is padding. */
    size_t position=0, written=0; /* position: samples decoded so far */
    int failed=0;
    for (size_t super=0; !failed && written<total && super+(size_t)info.superframeSize<=data_size;
         super+=(size_t)info.superframeSize) {
      size_t at=0;
      for (int n=0; n<info.framesInSuperframe && written<total; ++n) {
        int used=0;
        if (at>=(size_t)info.superframeSize || Atrac9Decode(handle,data+super+at,frame,&used) || used<=0 ||
            (size_t)used>(size_t)info.superframeSize-at) { failed=1; break; }
        at+=(size_t)used;
        for (int i=0; i<info.frameSamples && written<total; ++i, ++position) {
            if (position<delay) continue;
            int sum=0;
            for (int c=0; c<info.channels; ++c) sum+=frame[i*info.channels+c];
            out[written++]=(int16_t)(sum/info.channels);
        }
      }
    }
    free(frame);
    Atrac9ReleaseHandle(handle);
    if (!written) { free(out); return NULL; }
    *samples=written;
    *rate=info.samplingRate;
    return out;
}

void runtime_at9_wave_free(int16_t *pcm) {
    free(pcm);
}
