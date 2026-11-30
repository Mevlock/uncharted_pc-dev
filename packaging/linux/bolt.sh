#!/usr/bin/env bash
# BOLT on top of PGO (Linux only: llvm-bolt reads ELF; there is no BOLT for Windows' PE files):
#   1. a PGO build that keeps its relocations:
#        BB_PGO=use BB_PGO_DIR=$PWD/pgo-linux LDFLAGS=-Wl,--emit-relocs bash build.sh   (after rm out/gpu/CMakeCache.txt:
#        CMake takes LDFLAGS at a fresh configure only)
#   2. a branch profile of it in play: perf record -e cycles:u -j any,u -F 1999 -o perf.data -- <a game run>
#      (AMD Zen 4+: LBR v2, Intel: LBR; no root needed with perf_event_paranoid <= 2)
#   3. bash packaging/linux/bolt.sh perf.data  -> out/gpu/libbbgpu.so optimized in place (the input kept as .pre-bolt)
# The .sframe section is removed first: glibc's libc_nonshared.a (built with SFrame on Arch/CachyOS) brings one into
# every shared library, and BOLT 23 stops on its relocation ("unclaimed PC-relative relocation left in data"). Nothing
# in the port reads .sframe (exceptions and crash reports use .eh_frame, which BOLT keeps right); removing it moves no
# code, so the perf samples still match (same build id).
# Checked 2026-11-30 (RTX 5080, 9800X3D, U3 market route): taken branches -19.8%, hot code 487 KB apart from 1.5 MB
# cold; the BOLT build ran the route without faults.
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
perf_data=${1:?perf.data of a run of this build}
lib=out/gpu/libbbgpu.so
readelf -S "$lib" | grep -q '\.rela\.text' || { echo "$lib keeps no relocations: build it with LDFLAGS=-Wl,--emit-relocs" >&2; exit 1; }
work=out/bolt
mkdir -p "$work"
cp "$lib" "$work/libbbgpu.so.pre-bolt"
llvm-objcopy --remove-section=.sframe --remove-section=.rela.sframe "$lib" "$work/libbbgpu.so"
perf2bolt -p "$perf_data" -o "$work/bbgpu.fdata" "$work/libbbgpu.so" > "$work/perf2bolt.log" 2>&1 ||
    { tail -5 "$work/perf2bolt.log" >&2; exit 1; }
llvm-bolt "$work/libbbgpu.so" -o "$work/libbbgpu.bolt.so" -data="$work/bbgpu.fdata" -reorder-blocks=ext-tsp \
    -reorder-functions=cdsort -split-functions -split-all-cold -split-eh -dyno-stats -icf=1 -use-gnu-stack \
    > "$work/bolt.log" 2>&1 || { tail -8 "$work/bolt.log" >&2; exit 1; }
cp "$work/libbbgpu.bolt.so" "$lib"
grep -aE 'BOLT-INFO: (basic block reordering|splitting)|taken branches' "$work/bolt.log" | head -4
echo "BOLT: $lib optimized ($(du -h "$lib" | cut -f1)); the input is $work/libbbgpu.so.pre-bolt"
