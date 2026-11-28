/* Guest leaf functions' red zone on Windows (red_zone.c). */
#ifndef RED_ZONE_H
#define RED_ZONE_H
#include <stddef.h>
#include <stdint.h>

/* A loaded segment: offset in the image, size, ELF flags (1 execute, 2 write, 4 read). */
typedef struct { uint64_t address, size, flags; } RedZoneSegment;

/* Before guest code runs (the image still writable, after every other code patch): the memory
 * accesses of functions that keep data below rsp run from thunks with rsp 128 bytes lower.
 * BB_RED_ZONE=0 turns it off, BB_RED_ZONE=list prints each function and access. */
void red_zone_patch(unsigned char *image, uint64_t image_size, const RedZoneSegment *segments, size_t count);
/* Before red_zone_patch: the instruction at this image offset stays where it is, as the target of a branch does
 * (code outside the image jumps there: the cheats' stubs, runtime_cheats.c). */
void red_zone_keep_target(uint64_t offset);
/* Right after the image is mapped, before the GPU driver starts: address space for the thunks
 * as near the image as possible (the driver can take what is free near it). */
void red_zone_reserve(unsigned char *image, uint64_t image_size);
/* 1 when `address` is in a thunk: *site is the guest offset of the instructions it runs. */
int red_zone_site(uint64_t address, uint64_t *site);
/* Instruction starts of the guest's code for the patch passes that find their sites by a byte pattern: after
 * red_zone_code_open (the functions of each module's .eh_frame_hdr), red_zone_code_start says whether `offset` is
 * where an instruction of a listed function begins, decoded from that function's start (a jump padded with nops or
 * breakpoints by an earlier patch decodes as such). 0 too for an offset in no listed function or with no table. */
int red_zone_code_open(unsigned char *image, uint64_t image_size, const RedZoneSegment *segments, size_t count);
int red_zone_code_start(uint64_t offset);
/* 1 when `offset` is in a listed function that keeps data below rsp (or below its frame), as the red zone pass
 * decides it (1 too when it cannot be decoded for want of memory). */
int red_zone_code_keeps_red(uint64_t offset);
void red_zone_code_close(void);
/* The exception handler resolved a fault at `rip` (a guest page tracked by the GPU code). */
void red_zone_fault_handled(uint64_t rip);
#endif
