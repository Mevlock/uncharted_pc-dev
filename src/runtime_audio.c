/* libSceAudioOut on SDL3 audio streams. sceAudioOutOutput returns once per
 * buffer period on a steady clock, like PS4 hardware: FMOD's output thread
 * reads 256-frame slots out of its mixer's 512-frame ring, and returning in
 * bursts (whenever the device pulls a quantum) lets it overtake the mixer and
 * play stale halves - a click every 10.7 ms. The lowest SDL queue level of
 * each window is steered to two buffers or a little more (runtime_audio_level.h),
 * which also absorbs device clock drift. Without an audio device (headless runs,
 * BB_AUDIO=none) ports only follow the clock; a port whose device could not be
 * opened tries again every 2 s.
 *
 * Locks: each port's own (its fields; never held while a call sleeps for its period), then sdl_lock (SDL audio's
 * start and driver switch, every stream's creation and destruction, the speaker layout). A port's `stream` is written
 * with both held, so the driver switch can see every port's under sdl_lock alone. */
#define _GNU_SOURCE
#include "runtime.h"
#include "runtime_audio_level.h"
#include "gpu/bbgpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <stdarg.h>
#include <SDL3/SDL.h>

#define PORTS 25
#define ERR_NOT_OPENED ((int32_t)0x80260001)
#define ERR_INVALID_PORT ((int32_t)0x80260003)
#define ERR_INVALID_POINTER ((int32_t)0x80260004)

/* Issues #43/#47 (dialogue too quiet; U3's inner monologues the most): the games mix in 7.1 with the voices mostly on
 * the centre channel. BB_CENTRE_DB=<0..12> raises the 8-channel mix's centre by that many dB before the fold to the
 * speakers (stereo, 5.1 or 7.1); unset or 0: the mix as the game made it. A mix choice, so off by default. */
static float centre_gain(void) {
    static float gain=-1.0f;
    if (gain<0.0f) {
        const char *e=getenv("BB_CENTRE_DB");
        float db=e ? strtof(e,NULL) : 0.0f;
        if (!(db>0.0f)) db=0.0f;
        if (db>12.0f) db=12.0f;
        gain=SDL_powf(10.0f,db/20.0f);
        if (db>0.0f) printf("Runtime: audio centre channel (voices) raised by %.1f dB (BB_CENTRE_DB)\n",(double)db);
    }
    return gain;
}
#define ERR_PORT_FULL ((int32_t)0x80260005)
#define ERR_INVALID_SIZE ((int32_t)0x80260006)
#define ERR_INVALID_FORMAT ((int32_t)0x80260007)
#define ERR_INVALID_FREQ ((int32_t)0x80260008)
#define ERR_INVALID_VOLUME ((int32_t)0x80260009)
#define ERR_INVALID_TYPE ((int32_t)0x8026000A)
#define ERR_ALREADY_INIT ((int32_t)0x8026000E)
#define ERR_NOT_INIT ((int32_t)0x8026000F)
#define VOLUME_0DB 32768
#define RETRY_NS 2000000000ull   /* a port without a stream tries to open one again */
#define SPEAKERS_NS 2000000000ull /* the output device's speaker layout is looked at again */

typedef struct {
    int used, type, channels, is_float, frames, sample_bytes, std_layout;
    int out_channels; /* 8-channel ports: channels sent to SDL (2, 6 or 8); the game's mix is folded here */
    int plain_stereo; /* the device took only plain stereo: an 8-channel port stays folded to 2 */
    int32_t volume[8];
    float fade;                     /* the pause fade's gain (runtime_audio_fade_ms): 1 playing, 0 paused */
    SDL_AudioStream *stream;        /* NULL: the timer sink */
    unsigned speaker_epoch;         /* the speaker layout out_channels was set for */
    uint64_t retry_ns;              /* no stream: the next try to open one (0: never, SDL audio is off) */
    uint64_t next_deadline_ns;      /* next return of sceAudioOutOutput */
    uint64_t last_put_ns;           /* the last buffer queued (0: none yet on this stream) */
    AudioLevel level;
    uint64_t last_output_us;
    FILE *dump;                     /* BB_AUDIO_DUMP: raw converted PCM per port */
    int stats;
    uint64_t stat_start_ns, stat_last_ns, stat_max_gap_ns; /* BB_AUDIO_STATS */
    unsigned stat_starved, stat_buffers, stat_null, stat_pads, stat_clears; int stat_min_queued;
    pthread_mutex_t lock;           /* last: an open clears every field before it */
} Port;
typedef struct { uint16_t output; uint8_t channel, reserved; int16_t volume; uint16_t reroute; uint64_t flag, reserved64[2]; } PortState;
_Static_assert(sizeof(PortState)==32,"AudioOut port state layout");

static pthread_mutex_t init_lock=PTHREAD_MUTEX_INITIALIZER;
static Port ports[PORTS];
static int initialized, sdl_ready=-1;
static size_t buffers_out, ports_opened;
static pthread_once_t locks_once=PTHREAD_ONCE_INIT;
/* The ports' locks are made once and never again: an open of a slot another thread still waits on (a stale handle)
 * must not initialise a mutex in use (review 2026-11-27b audio M1). */
static void make_locks(void) { for (int i=0;i<PORTS;++i) pthread_mutex_init(&ports[i].lock,NULL); }

static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (uint64_t)t.tv_sec*1000000000u+(uint64_t)t.tv_nsec; }
static void sleep_until(uint64_t deadline) {
#ifdef _WIN32
    /* winpthreads' clock_nanosleep only takes CLOCK_REALTIME (EINVAL otherwise). */
    for (uint64_t now=now_ns(); now<deadline; now=now_ns()) compat_sleep_ns(deadline-now);
#else
    struct timespec t={(time_t)(deadline/1000000000u),(long)(deadline%1000000000u)};
    while (clock_nanosleep(CLOCK_MONOTONIC,TIMER_ABSTIME,&t,NULL)) {}
#endif
}
/* One Runtime line, flushed so it keeps its place between the stdout and stderr lines of the log. */
static void audio_note(const char *format, ...) __attribute__((format(printf,1,2)));
static void audio_note(const char *format, ...) {
    va_list args;
    va_start(args,format);
    vprintf(format,args);
    va_end(args);
    fflush(stdout);
}
static pthread_mutex_t sdl_lock=PTHREAD_MUTEX_INITIALIZER;
/* From drakolordx7's change in the upstream port (a50d3ff8, PR #392): the speaker layout the games are told
 * (sceAudioOutGetPortState: channel) and that 8-channel ports are mixed down to here: 2, 6 (5.1) or 8 (7.1).
 * BB_SPEAKERS = auto (the default output device's channel count; Windows' speaker setup picks it), stereo/2,
 * 5.1/6, 7.1/8. A device that reports no channels (WASAPI cannot read the format of some sound cards) counts
 * as stereo. Auto follows the default device: SDL moves the streams to a new default device on its own, and a
 * 7.1 mix sent to a stereo one went through SDL's downmix, far too quiet (review 2026-11-27b audio G3). */
static int speakers, speakers_fixed; /* under sdl_lock */
static unsigned speaker_epoch;        /* changes of `speakers` (atomic reads outside sdl_lock) */
static uint64_t speakers_polled_ns;
static int device_speakers(int *device) {
    SDL_AudioSpec spec={0};
    *device=0;
    if (sdl_ready>0 && SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,&spec,NULL)) *device=spec.channels;
    return *device>=8 ? 8 : *device>=6 ? 6 : 2;
}
/* Needs sdl_lock. */
static int speaker_count_locked(void) {
    if (speakers) return speakers;
    const char *mode=getenv("BB_SPEAKERS");
    int device=0;
    if (mode && (!strcmp(mode,"2") || !strcmp(mode,"stereo"))) speakers=2;
    else if (mode && (!strcmp(mode,"6") || !strcmp(mode,"5.1"))) speakers=6;
    else if (mode && (!strcmp(mode,"8") || !strcmp(mode,"7.1"))) speakers=8;
    speakers_fixed=speakers!=0;
    if (!speakers_fixed) speakers=device_speakers(&device);
    __atomic_store_n(&speakers_polled_ns,now_ns(),__ATOMIC_RELAXED);
    audio_note("Runtime: speakers %s (output device %d channels): the game is told %d channels\n",
               mode && *mode ? mode : "auto",device,speakers);
    if (!speakers_fixed && device<=0)
        audio_note("Runtime: speakers: the output device reports 0 channels (%s); treating it as stereo\n",
                   SDL_GetError()[0] ? SDL_GetError() : "format unknown");
    return speakers;
}
static int speaker_count(void) {
    pthread_mutex_lock(&sdl_lock);
    const int n=speaker_count_locked();
    pthread_mutex_unlock(&sdl_lock);
    return n;
}
/* Every 2 s: the default device's layout again (auto only). Needs sdl_lock. */
static void speakers_poll_locked(uint64_t now) {
    if (!speakers || now-speakers_polled_ns<SPEAKERS_NS) return;
    __atomic_store_n(&speakers_polled_ns,now,__ATOMIC_RELAXED);
    if (speakers_fixed) return;
    int device=0;
    const int n=device_speakers(&device);
    if (device<=0 || n==speakers) return; /* (no device for now: the layout it had) */
    audio_note("Runtime: speakers: the output device now has %d channels: 8-channel ports go out as %d (was %d)\n",
               device,n,speakers);
    speakers=n;
    __atomic_add_fetch(&speaker_epoch,1,__ATOMIC_RELEASE);
}
static int explicit_driver; /* SDL_AUDIO_DRIVER or BB_AUDIO names the backend: never switch away from it */
static int driver_switches; /* SDL audio restarted on another driver (open_stream); under sdl_lock */
/* Needs sdl_lock. */
static int sdl_audio(void) {
    if (sdl_ready<0) {
        const char *mode=getenv("BB_AUDIO"), *hint=SDL_GetHint(SDL_HINT_AUDIO_DRIVER);
        explicit_driver=(hint && *hint) || (mode && *mode && strcmp(mode,"none"));
        sdl_ready = (!mode || strcmp(mode,"none")) && SDL_InitSubSystem(SDL_INIT_AUDIO);
        audio_note("Runtime: audio backend %s\n", sdl_ready ? SDL_GetCurrentAudioDriver() : "timer (silent)");
    }
    return sdl_ready>0;
}
static SDL_AudioStream *open_with(const SDL_AudioSpec *device, const SDL_AudioSpec *input) {
    SDL_AudioStream *stream=SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,device,NULL,NULL);
    /* The game's samples keep their own format; SDL converts them to what the device took. */
    if (stream && device!=input && !SDL_SetAudioStreamFormat(stream,input,NULL)) {
        SDL_DestroyAudioStream(stream);
        return NULL;
    }
    return stream;
}
static const char *format_name(SDL_AudioFormat f) { return f==SDL_AUDIO_F32 ? "float" : "S16"; }
/* The requested format first, then plain stereo S16 at 48000 and 44100 Hz. Once a plain format worked, later ports
 * start with it. With a plain format, more than two channels go in as stereo (`*input_channels`: the caller folds
 * them, SDL's own downmix is far too quiet). `quiet`: no lines for failures (the retries). Needs sdl_lock. */
static int plain_format=-1;
static SDL_AudioStream *open_formats(int id, const SDL_AudioSpec *want, int *input_channels, int quiet) {
    static const SDL_AudioSpec plains[2]={{SDL_AUDIO_S16,2,48000},{SDL_AUDIO_S16,2,44100}};
    SDL_AudioStream *stream;
    *input_channels=want->channels;
    if (plain_format<0) {
        if ((stream=open_with(want,want))) return stream;
        if (!quiet) audio_note("Runtime: audio port %d: SDL could not open the device as %d ch %s %d Hz (%s)\n",
                               id,want->channels,format_name(want->format),want->freq,SDL_GetError());
    }
    const SDL_AudioSpec input={want->format,want->channels>2 ? 2 : want->channels,want->freq};
    for (int i=plain_format<0 ? 0 : plain_format;i<2;++i) {
        if ((stream=open_with(&plains[i],&input))) {
            plain_format=i;
            *input_channels=input.channels;
            if (!quiet) audio_note("Runtime: audio port %d: opened the device as stereo S16 %d Hz instead (SDL converts the game's audio)\n",
                                   id,plains[i].freq);
            return stream;
        }
        if (!quiet) audio_note("Runtime: audio port %d: SDL could not open the device as stereo S16 %d Hz either (%s)\n",
                               id,plains[i].freq,SDL_GetError());
    }
    return NULL;
}
/* Opens the stream of a port: requested format, plain formats, then (once per process, when the user did not pick a
 * backend and a playback device is there) SDL's DirectSound driver in place of WASAPI. SDL3 has no winmm driver. NULL
 * means the port runs on the timer sink for now. Needs sdl_lock. */
static SDL_AudioStream *open_stream(int id, const SDL_AudioSpec *want, int *input_channels, int quiet) {
    static int switched;
    SDL_AudioStream *stream=open_formats(id,want,input_channels,quiet);
    const char *driver=SDL_GetCurrentAudioDriver();
    if (stream || switched || explicit_driver || !driver || strcmp(driver,"wasapi")) return stream;
    for (int i=0;i<PORTS;++i) if (ports[i].stream) {
        if (!quiet) audio_note("Runtime: audio port %d: WASAPI failed, but port %d is playing on it; keeping the driver\n",id,i);
        return NULL;
    }
    /* No playback device at all (Bluetooth headphones still connecting, a monitor that is off): no driver helps, the
     * port tries again (audio_retry) and the switch stays for a device WASAPI really cannot open. */
    int devices=0;
    SDL_free(SDL_GetAudioPlaybackDevices(&devices));
    if (devices<=0) {
        if (!quiet) audio_note("Runtime: audio port %d: no playback device; the port tries again every 2 s\n",id);
        return NULL;
    }
    /* Quitting SDL audio drops every stream and device, which is why no other port may hold one; the menu sounds' are
       used only under sdl_lock and opened again after it (runtime_audio_side_begin). */
    switched=1;
    audio_note("Runtime: audio port %d: WASAPI failed; switching SDL audio to the directsound driver\n",id);
    ++driver_switches;
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER,"directsound");
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        audio_note("Runtime: audio: the directsound driver failed to start (%s); back to the default driver\n",SDL_GetError());
        SDL_ResetHint(SDL_HINT_AUDIO_DRIVER);
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            audio_note("Runtime: audio: SDL audio can not be restarted (%s); audio is silent\n",SDL_GetError());
            sdl_ready=0;
        }
    }
    audio_note("Runtime: audio backend %s after the switch\n",sdl_ready>0 ? SDL_GetCurrentAudioDriver() : "none");
    if (sdl_ready<=0) return NULL;
    plain_format=-1;
    stream=open_formats(id,want,input_channels,0);
    if (stream) audio_note("Runtime: audio port %d: sound works on the %s driver\n",id,SDL_GetCurrentAudioDriver());
    return stream;
}
/* The port's stream at its layout, or the next retry. Needs the port's lock and sdl_lock. */
static void open_port(Port *p, int quiet) {
    const int id=(int)(p-ports);
    p->out_channels = p->channels==8 ? speaker_count_locked() : p->channels;
    p->speaker_epoch=__atomic_load_n(&speaker_epoch,__ATOMIC_ACQUIRE);
    /* The game mixes for the layout it is told (speaker_count). A stereo-only mix leaves the surround channels empty:
       SDL's own 7.1 to stereo downmix scales the front pair by about 0.3 (far too quiet), so fewer speakers than 7.1
       are folded here instead. */
    SDL_AudioSpec spec={p->is_float ? SDL_AUDIO_F32 : SDL_AUDIO_S16, p->out_channels, 48000};
    int input_channels=p->out_channels;
    SDL_AudioStream *stream=open_stream(id,&spec,&input_channels,quiet);
    p->plain_stereo = stream && input_channels!=p->out_channels;
    if (p->plain_stereo) p->out_channels=input_channels;
    p->stream=stream;
    p->retry_ns = stream || sdl_ready<=0 ? 0 : now_ns()+RETRY_NS;
    if (stream) {
        SDL_ResumeAudioStreamDevice(stream);
        memset(&p->level,0,sizeof(p->level));
        p->last_put_ns=0;
    } else if (!quiet) {
        audio_note("Runtime: SDL audio stream failed (%s); port %d uses the timer sink%s\n",SDL_GetError(),id,
                   p->retry_ns ? " and tries again every 2 s" : "");
    }
}
static int port_range(int type, int *first, int *last) {
    switch (type) {
    case 0: *first=0; *last=7; return 1;      /* main */
    case 1: *first=8; *last=8; return 1;      /* bgm */
    case 2: *first=9; *last=12; return 1;     /* voice */
    case 3: *first=13; *last=16; return 1;    /* personal */
    case 4: *first=17; *last=20; return 1;    /* pad speaker */
    case 126: *first=21; *last=22; return 1;  /* audio3d */
    case 127: *first=23; *last=24; return 1;  /* aux */
    default: return 0;
    }
}
/* The open port of a handle, locked; NULL and the error otherwise. */
static Port *lock_port(int32_t handle, int32_t *error) {
    const int id=handle & 0xff;
    if ((handle & 0x3f000000)!=0x20000000 || id>=PORTS) { *error=ERR_INVALID_PORT; return NULL; }
    pthread_once(&locks_once,make_locks);
    Port *p=&ports[id];
    pthread_mutex_lock(&p->lock);
    if (!p->used) { pthread_mutex_unlock(&p->lock); *error=ERR_NOT_OPENED; return NULL; }
    return p;
}

static ABI int32_t audio_init(void) {
    pthread_once(&locks_once,make_locks);
    pthread_mutex_lock(&init_lock);
    int32_t r=initialized ? ERR_ALREADY_INIT : 0;
    initialized=1;
    pthread_mutex_unlock(&init_lock);
    return r;
}
static ABI int32_t audio_open(int32_t user, int32_t type, int32_t index, uint32_t length, uint32_t freq, uint32_t param) {
    (void)user; (void)index;
    if (!initialized) return ERR_NOT_INIT;
    if (!length || length>2048 || (length & 0xff)) return ERR_INVALID_SIZE;
    if (freq!=48000) return ERR_INVALID_FREQ;
    uint32_t format=param & 0xff;
    if (format>7) return ERR_INVALID_FORMAT;
    int first, last;
    if (!port_range(type,&first,&last)) return ERR_INVALID_TYPE;
    static const int channels[8]={1,2,8,1,2,8,8,8};
    pthread_once(&locks_once,make_locks);
    Port *p=NULL;
    for (int i=first;i<=last && !p;++i) {
        pthread_mutex_lock(&ports[i].lock);
        if (!ports[i].used) p=&ports[i];
        else pthread_mutex_unlock(&ports[i].lock);
    }
    if (!p) return ERR_PORT_FULL;
    const int id=(int)(p-ports);
    memset(p,0,offsetof(Port,lock));
    p->used=1; p->type=type; p->channels=channels[format]; p->is_float=format>=3 && format!=6;
    p->sample_bytes=p->is_float ? 4 : 2; p->frames=(int)length; p->std_layout=format>=6;
    p->out_channels=p->channels;
    for (int c=0;c<8;++c) p->volume[c]=VOLUME_0DB;
    p->fade=1.0f;
    /* (the device is opened with only this port's lock and sdl_lock held: the other ports play on meanwhile, G4) */
    pthread_mutex_lock(&sdl_lock);
    if (sdl_audio()) open_port(p,0);
    pthread_mutex_unlock(&sdl_lock);
    p->stats=getenv("BB_AUDIO_STATS")!=NULL;
    const char *dump=getenv("BB_AUDIO_DUMP");
    if (dump) {
        char path[4096];
        snprintf(path,sizeof(path),"%s.port%d.%dch.%s",dump,id,p->channels,p->is_float ? "f32" : "s16");
        p->dump=fopen(path,"wb");
    }
    __atomic_add_fetch(&ports_opened,1,__ATOMIC_RELAXED);
    printf("Runtime: audio port %d opened (type %d, %d ch, %s, %u frames%s)\n",id,type,p->channels,p->is_float ? "float" : "s16",length,
           p->out_channels==2 && p->channels==8 ? ", folded to stereo" : p->out_channels==6 && p->channels==8 ? ", folded to 5.1" : "");
    pthread_mutex_unlock(&p->lock);
    return (type<<16) | id | 0x20000000;
}
static ABI int32_t audio_close(int32_t handle) {
    int32_t error=0;
    Port *p=lock_port(handle,&error);
    if (!p) return error;
    pthread_mutex_lock(&sdl_lock);
    if (p->stream) SDL_DestroyAudioStream(p->stream);
    p->stream=NULL;
    pthread_mutex_unlock(&sdl_lock);
    if (p->dump) fclose(p->dump);
    p->dump=NULL;
    p->used=0;
    pthread_mutex_unlock(&p->lock);
    return 0;
}
/* bbport: the game's sound while the shader preparation page shows (BB_PREP_AUDIO): 'a' audible (default: the page
 * keeps to half the threads, or the music stuttered); experiments: 'm' mute (it plays on silently and is heard from
 * where it got to), 'p' pause (the output call waits until the page closes; U3 then asserted in DestroyMutex,
 * 0x80020010: a lock still held by the waiting sound thread). vk_pipeline_serialization.cpp reads the same switch for
 * the thread count. */
static char prep_audio_mode(void) {
    static char mode;
    if (!mode) { const char *e=getenv("BB_PREP_AUDIO"); mode=e && (e[0]=='m' || e[0]=='p') ? e[0] : 'a'; }
    return mode;
}
static void output_waits(void) {
    if (prep_audio_mode()=='p') {
        while (bbgpu_preparation_screen()) SDL_Delay(10);
    }
    runtime_freeze_point();
}
static uint64_t port_period(const Port *p) { return (uint64_t)p->frames*1000000000u/48000u; }
/* A call's period on the port: the time to sleep until (0: none). Needs the port's lock. With `advance` 0 (no data:
 * on the PS4 the call waits for the previous output to finish) it waits for the current period's end only. */
static uint64_t take_period(Port *p, int advance) {
    const uint64_t period=port_period(p), now=now_ns();
    if (!advance) return p->next_deadline_ns>now ? p->next_deadline_ns : 0;
    uint64_t wake=0;
    if (!p->next_deadline_ns || now>p->next_deadline_ns+8*period) p->next_deadline_ns=now; /* start or stall: restart cadence */
    else wake=p->next_deadline_ns;
    p->next_deadline_ns+=period;
    return wake;
}
/* The speaker layout changed: an 8-channel port's stream takes the new channel count (the fold follows). Needs the
 * port's lock. */
static void follow_speakers(Port *p, uint64_t now) {
    if (p->channels!=8) return; /* (only the 8-channel mix is folded) */
    if (__atomic_load_n(&speakers_polled_ns,__ATOMIC_RELAXED)+SPEAKERS_NS<=now ||
        p->speaker_epoch!=__atomic_load_n(&speaker_epoch,__ATOMIC_ACQUIRE)) {
        pthread_mutex_lock(&sdl_lock);
        speakers_poll_locked(now);
        const unsigned epoch=__atomic_load_n(&speaker_epoch,__ATOMIC_ACQUIRE);
        if (p->speaker_epoch!=epoch && p->stream && !p->plain_stereo) {
            const SDL_AudioSpec spec={p->is_float ? SDL_AUDIO_F32 : SDL_AUDIO_S16, speakers, 48000};
            if (SDL_SetAudioStreamFormat(p->stream,&spec,NULL)) p->out_channels=speakers;
        }
        p->speaker_epoch=epoch;
        pthread_mutex_unlock(&sdl_lock);
    }
}
/* One buffer into the port. `steer`: the queue control's correction for the deadline of the port that paces the
 * call (set when this port ran it; `self_paced`: this port paces, the correction goes to its own deadline). */
static int32_t put_port(int32_t handle, const void *data, int self_paced, int64_t *steer, int *steered) {
    int32_t error=0;
    Port *p=lock_port(handle,&error);
    if (!p) return error;
    const size_t samples=(size_t)p->frames*(size_t)p->channels, bytes=samples*(size_t)p->sample_bytes;
    const uint64_t period=port_period(p);
    uint64_t now=now_ns();
    if (!data) {
        if (p->stats) ++p->stat_null;
        p->last_output_us=now/1000;
        pthread_mutex_unlock(&p->lock);
        return 0;
    }
    /* No stream (no device at the open, S1): another try every 2 s. */
    if (!p->stream && p->retry_ns && now>=p->retry_ns) {
        pthread_mutex_lock(&sdl_lock);
        if (sdl_ready>0) {
            open_port(p,1);
            if (p->stream) audio_note("Runtime: audio port %d: the output device opened now; sound is back\n",(int)(p-ports));
        } else p->retry_ns=0;
        pthread_mutex_unlock(&sdl_lock);
        now=now_ns();
    }
    if (p->stream) follow_speakers(p,now);
    const int fresh=!p->last_put_ns || now-p->last_put_ns>8*period;
    p->last_put_ns=now;
    /* Apply per-channel volume and map PS4 8ch (L R C LFE SL SR BL BR) to SDL 7.1 order. */
    unsigned char converted[2048*8*4];
    static const int remap[8]={0,1,2,3,6,7,4,5};
    const float centre=centre_gain();
    /* No SDL stream (timer sink, BB_AUDIO=none) and no dump: nothing takes the samples. */
    const int wanted=p->stream || p->dump;
    /* The background and menu pauses (runtime_thread.c) start a fade's length late: the sound fades out meanwhile,
       and in again from where it stopped once the game runs on (BB_AUDIO_FADE_MS=0: cut and back at once). */
    const unsigned fade_ms=runtime_audio_fade_ms();
    const float fade_to=fade_ms && (runtime_freeze_reasons()&(2u|8u)) ? 0.0f : 1.0f;
    const float fade_step=fade_ms ? 1.0f/((float)fade_ms*48.0f) : 1.0f;
    if (wanted) for (size_t f=0;f<(size_t)p->frames;++f) {
        if (p->fade<fade_to) p->fade=p->fade+fade_step<fade_to ? p->fade+fade_step : fade_to;
        else if (p->fade>fade_to) p->fade=p->fade-fade_step>fade_to ? p->fade-fade_step : fade_to;
        for (int c=0;c<p->channels;++c) {
            int target=p->channels==8 && !p->std_layout ? remap[c] : c;
            size_t from=f*(size_t)p->channels+(size_t)c, to=f*(size_t)p->channels+(size_t)target;
            float gain=(float)p->volume[c]/VOLUME_0DB*p->fade;
            if (p->channels==8 && target==2) gain*=centre;
            if (p->is_float) { float v; memcpy(&v,(const char *)data+from*4,4); v*=gain; memcpy(converted+to*4,&v,4); }
            else { int16_t v; memcpy(&v,(const char *)data+from*2,2); v=(int16_t)SDL_clamp((float)v*gain,-32768.0f,32767.0f); memcpy(converted+to*2,&v,2); }
        }
    }
    if (p->dump) fwrite(converted,1,bytes,p->dump);
    /* Fewer speakers than the game's 7.1 mix: stereo gets FL/FR at full level and centre and
       surrounds at -3 dB (LFE dropped); 5.1 keeps FL FR FC LFE and adds the back pair to the
       sides at -3 dB. */
    const unsigned char *queue_data=converted;
    size_t queue_bytes=bytes;
    unsigned char folded[2048*6*4];
    if (p->stream && p->channels==8 && p->out_channels>0 && p->out_channels<8) {
        const int n=p->out_channels;
        for (size_t f=0;f<(size_t)p->frames;++f) {
            float s[8], o[6];
            for (int c=0;c<8;++c) {
                if (p->is_float) memcpy(&s[c],converted+(f*8+(size_t)c)*4,4);
                else { int16_t v; memcpy(&v,converted+(f*8+(size_t)c)*2,2); s[c]=(float)v/32768.0f; }
            }
            /* SDL 7.1 order: FL FR FC LFE BL BR SL SR */
            if (n==6) { o[0]=s[0]; o[1]=s[1]; o[2]=s[2]; o[3]=s[3]; o[4]=s[6]+0.7071f*s[4]; o[5]=s[7]+0.7071f*s[5]; }
            else { o[0]=s[0]+0.7071f*(s[2]+s[4]+s[6]); o[1]=s[1]+0.7071f*(s[2]+s[5]+s[7]); }
            for (int c=0;c<n;++c) {
                float v=o[c]>1.0f ? 1.0f : o[c]<-1.0f ? -1.0f : o[c];
                if (p->is_float) memcpy(folded+(f*(size_t)n+(size_t)c)*4,&v,4);
                else { int16_t a=(int16_t)(v*32767.0f); memcpy(folded+(f*(size_t)n+(size_t)c)*2,&a,2); }
            }
        }
        queue_data=folded;
        queue_bytes=(size_t)p->frames*(size_t)n*(size_t)p->sample_bytes;
    }
    if (p->stats && !p->stat_start_ns) { p->stat_start_ns=p->stat_last_ns=now; p->stat_min_queued=1<<30; }
    if (p->stream) {
        static const unsigned char silence[2048*8*4];
        const int qb=(int)queue_bytes, queued=SDL_GetAudioStreamQueued(p->stream);
        const AudioLevelStep step=audio_level_step(&p->level,queued,qb,period,now,fresh);
        if (step.clear) SDL_ClearAudioStream(p->stream);
        for (int left=step.pad_bytes;left>0;) {
            const int n=left<(int)sizeof(silence) ? left : (int)sizeof(silence);
            SDL_PutAudioStreamData(p->stream,silence,n);
            left-=n;
        }
        if (self_paced) p->next_deadline_ns+=(uint64_t)p->level.adjust_ns;
        else { *steer=p->level.adjust_ns; *steered=1; }
        /* BB_PREP_AUDIO=mute: silent while the preparation page shows; the game's output goes on at its pace,
         * only its samples are replaced. */
        const int silent=prep_audio_mode()=='m' && bbgpu_preparation_screen() && qb<=(int)sizeof(silence);
        SDL_PutAudioStreamData(p->stream,silent ? (const void *)silence : queue_data,qb);
        if (p->stats) {
            if (queued<p->stat_min_queued) p->stat_min_queued=queued;
            if (queued==0) ++p->stat_starved;
            p->stat_pads+=step.pad_bytes!=0 && !step.clear;
            p->stat_clears+=step.clear;
        }
    }
    if (p->stats) {
        if (now-p->stat_last_ns>p->stat_max_gap_ns) p->stat_max_gap_ns=now-p->stat_last_ns;
        p->stat_last_ns=now; ++p->stat_buffers;
        if (now-p->stat_start_ns>=5000000000u) {
            printf("Audio stats port %d: %u buffers/5s (expected %u), max gap %.2f ms, min queued %d bytes, starved %u, "
                   "silence pads %u, backlog drops %u, target %d buffers, no-data calls %u%s\n",
                   (int)(p-ports),p->stat_buffers,(unsigned)(5u*48000u/(unsigned)p->frames),p->stat_max_gap_ns/1e6,
                   p->stat_min_queued==1<<30 ? -1 : p->stat_min_queued,p->stat_starved,p->stat_pads,p->stat_clears,
                   p->level.target,p->stat_null,p->stream ? "" : " (no stream: the timer sink)");
            p->stat_start_ns=now; p->stat_max_gap_ns=0; p->stat_starved=0; p->stat_buffers=0; p->stat_min_queued=1<<30;
            p->stat_null=0; p->stat_pads=0; p->stat_clears=0;
        }
    }
    __atomic_add_fetch(&buffers_out,1,__ATOMIC_RELAXED);
    p->last_output_us=now_ns()/1000;
    pthread_mutex_unlock(&p->lock);
    return (int32_t)samples;
}
/* The correction a port of the call made, to the pacing port's deadline. */
static void steer_pacer(int32_t handle, int64_t adjust) {
    int32_t error=0;
    Port *p=lock_port(handle,&error);
    if (!p) return;
    if (p->next_deadline_ns) p->next_deadline_ns+=(uint64_t)adjust;
    pthread_mutex_unlock(&p->lock);
}
/* The call sleeps for its period with no lock held (a close or another port's output never waits behind it, G4). */
static ABI int32_t audio_output(int32_t handle, const void *data) {
    output_waits();
    int32_t error=0;
    Port *p=lock_port(handle,&error);
    if (!p) return error;
    const uint64_t wake=take_period(p,data!=NULL);
    pthread_mutex_unlock(&p->lock);
    if (wake) sleep_until(wake);
    int64_t steer=0;
    int steered=0;
    return put_port(handle,data,1,&steer,&steered);
}
typedef struct { int32_t handle; const void *data; } OutputParam;
static ABI int32_t audio_outputs(const OutputParam *params, uint32_t count) {
    if (!params) return ERR_INVALID_POINTER;
    if (!count || count>PORTS) return ERR_PORT_FULL;
    output_waits();
    /* One period per call for the whole set (FMOD feeds main and BGM together: pacing every port would halve the rate
       and starve both), on the first open port of the set, with data or without: with a first port fed nothing, no
       port paced and the thread ran free, queueing the others' buffers without bound (review 2026-11-27b audio S3). */
    int pacer=-1;
    uint64_t wake=0;
    for (uint32_t i=0;i<count && pacer<0;++i) {
        int32_t error=0;
        Port *p=lock_port(params[i].handle,&error);
        if (!p) continue;
        wake=take_period(p,1);
        pacer=(int)i;
        pthread_mutex_unlock(&p->lock);
    }
    if (wake) sleep_until(wake);
    /* Every port gets its buffer even when one of the set fails (M5); the first error is returned. The pacing port's
       deadline follows the queue of the first port that has a stream and data. */
    int32_t result=0, first_error=0;
    int steered=0;
    int64_t steer=0;
    for (uint32_t i=0;i<count;++i) {
        int64_t adjust=0;
        int took=0;
        const int32_t r=put_port(params[i].handle,params[i].data,0,&adjust,&took);
        if (r<0) { if (!first_error) first_error=r; continue; }
        result=r;
        if (took && !steered) { steer=adjust; steered=1; }
    }
    if (steered && steer && pacer>=0) steer_pacer(params[pacer].handle,steer);
    return first_error ? first_error : result;
}
static ABI int32_t audio_volume(int32_t handle, int32_t flags, const int32_t *volume) {
    int32_t error=0;
    Port *p=lock_port(handle,&error);
    if (!p) return error;
    if (!volume) { pthread_mutex_unlock(&p->lock); return ERR_INVALID_POINTER; }
    for (int c=0;c<8;++c) if (flags & (1<<c)) {
        if (volume[c]<0 || volume[c]>VOLUME_0DB) { pthread_mutex_unlock(&p->lock); return ERR_INVALID_VOLUME; }
        p->volume[c]=volume[c];
    }
    pthread_mutex_unlock(&p->lock);
    return 0;
}
static ABI int32_t audio_state(int32_t handle, PortState *state) {
    int32_t error=0;
    Port *p=lock_port(handle,&error);
    if (!p) return error;
    const int type=p->type, channels=p->channels;
    pthread_mutex_unlock(&p->lock);
    if (!state) return ERR_INVALID_POINTER;
    memset(state,0,sizeof(*state));
    switch (type) {
    case 2: case 3: state->output=0x40; state->channel=1; break;          /* headphone */
    case 4: state->output=0x04; state->channel=1; state->volume=127; break; /* pad speaker */
    /* The speaker layout of the output: the game picks its mix (stereo, 5.1, 7.1) from this. */
    default: state->output=0x01; state->channel=(uint8_t)(channels>2 ? speaker_count() : channels); break;
    }
    return 0;
}
static ABI int32_t audio_last_time(int32_t handle, uint64_t *time) {
    int32_t error=0;
    Port *p=lock_port(handle,&error);
    if (!p) return error;
    const uint64_t last=p->last_output_us;
    pthread_mutex_unlock(&p->lock);
    if (!time) return ERR_INVALID_POINTER;
    *time=last; return 0;
}

static const RuntimeExport exports[]={
    {"sceAudioOutInit",audio_init}, {"sceAudioOutOpen",audio_open}, {"sceAudioOutClose",audio_close},
    {"sceAudioOutOutput",audio_output}, {"sceAudioOutOutputs",audio_outputs},
    {"sceAudioOutSetVolume",audio_volume}, {"sceAudioOutGetPortState",audio_state},
    {"sceAudioOutGetLastOutputTime",audio_last_time},
};
uintptr_t runtime_audio_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
/* SDL audio for the overlay's menu sounds (bbport_menusound.cpp): this file is the one owner of SDL audio. A
 * reference of their own (SDL_InitSubSystem) would keep the WASAPI -> DirectSound switch above from restarting SDL
 * audio, and the ports opened after it silent. Their device and streams are used only between begin and end (always
 * paired), which hold off the switch. begin: the count of switches so far, or -1 when SDL audio is not there (BB_AUDIO
 * none, a failed start or restart). A switch destroys every SDL device and stream, theirs too: when the count
 * changed, they open new ones. */
int runtime_audio_side_begin(void) {
    pthread_mutex_lock(&sdl_lock);
    return sdl_audio() ? driver_switches : -1;
}
void runtime_audio_side_end(void) { pthread_mutex_unlock(&sdl_lock); }
void runtime_audio_report(void) { printf("Runtime: audio ports opened=%zu, buffers output=%zu\n",ports_opened,buffers_out); }
