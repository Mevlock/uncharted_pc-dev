/* Explicit guest timeval layout; host pointers never escape this boundary. */
#define _DEFAULT_SOURCE
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
void runtime_guest_realtime(struct timespec *t);
typedef struct { int64_t seconds, microseconds; } GuestTimeval;
typedef struct { int32_t minuteswest, dsttime; } GuestTimezone;
static ABI int guest_gettimeofday(GuestTimeval *value,GuestTimezone *zone) {
    struct timeval t;
#ifdef _WIN32
    if (gettimeofday(&t,NULL)) { perror("STOP: host gettimeofday failed"); runtime_quit(21); }
    if (zone) { zone->minuteswest=(int32_t)(-compat_utc_offset((time_t)t.tv_sec)/60); zone->dsttime=0; }
#else
    struct timezone z;
    if (gettimeofday(&t,&z)) {
        /* Guest errno/TLS failure path is not implemented yet. */
        perror("STOP: host gettimeofday failed"); runtime_quit(21);
    }
    (void)z;
    /* Linux (2026-11-30): the local offset, as on Windows and in the other clocks (tm_gmtoff); the kernel's
     * timezone (gettimeofday's second argument) is UTC on nearly every system. */
    if (zone) {
        struct tm local;
        const time_t now=(time_t)t.tv_sec;
        zone->minuteswest=localtime_r(&now,&local) ? (int32_t)(-local.tm_gmtoff/60) : 0;
        zone->dsttime=0;
    }
#endif
    if (value) {
        struct timespec s={t.tv_sec,(long)t.tv_usec*1000};
        runtime_guest_realtime(&s); /* BB_TIME_SCALE */
        value->seconds=s.tv_sec; value->microseconds=s.tv_nsec/1000;
    }
    return 0;
}
uintptr_t runtime_time_resolve(const char *name) {
    if (!strcmp(name,"n88vx3C5nW8#I#J")) return (uintptr_t)guest_gettimeofday;
    return 0;
}
