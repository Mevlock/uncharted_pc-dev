#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")"
mkdir -p out
# Windows: MSYS2 CLANG64 (packages in packaging/windows/README.md). The GPU library is static
# there and CMake links bb-probe.exe as well; clang PGO with pgo/merged.profdata, LTO off by default.
case $(uname -s) in
MINGW*|MSYS*)
    # shellcheck source=msys2-env.sh
    source ./msys2-env.sh
    # MSYS2's Vulkan headers, as on the GitHub runner: an installed Vulkan SDK (VULKAN_SDK) would
    # point CMake at its own, older headers, which lack extensions the port uses.
    unset VULKAN_SDK
    for tool in clang cmake ninja pkg-config; do
        command -v "$tool" >/dev/null || { echo "Need $tool from MSYS2 CLANG64 (packaging/windows/README.md)." >&2; exit 1; }
    done
    if [[ ! -f gpu/third_party/fsr-vulkan/CMakeLists.txt || ! -f gpu/third_party/imgui/imgui.h ||
          ! -f gpu/third_party/xbyak/xbyak/xbyak.h ]]; then
        git submodule update --init --recursive
    fi
    for patch in gpu/patches/fsr-vulkan/*.patch; do
        if ! git -C gpu/third_party/fsr-vulkan apply --reverse --check "$PWD/$patch" 2>/dev/null; then
            git -C gpu/third_party/fsr-vulkan apply "$PWD/$patch"
        fi
    done
    # perf7: BB_PGO=generate|use|off (use = pgo/merged.profdata, see gpu/CMakeLists.txt), BB_LTO=ON|OFF.
    # Default: the committed profile when it is there (release builds are PGO builds).
    pgo=${BB_PGO:-}
    if [[ -z $pgo ]]; then
        if [[ -f pgo/merged.profdata ]]; then pgo=use; else pgo=off; fi
    fi
    if [[ $pgo == use && ! -f pgo/merged.profdata ]]; then
        echo 'BB_PGO=use needs pgo/merged.profdata.' >&2; exit 1
    fi
    # libc++ stamps its version into the names of its internal helpers (abi tag "nqe230103" =
    # 23.1.3): with any other clang (the GitHub runner updates MSYS2) none of them matched the
    # profile, two thirds of it (0.3.6.41's release build). The profile gets this compiler's
    # stamp, in a copy under out/pgo; code that really changed in libc++ is still skipped.
    pgo_dir=$PWD/pgo
    if [[ $pgo == use ]]; then
        here=$(echo '#include <version>' | clang++ -x c++ -dM -E - | awk '/define _LIBCPP_VERSION /{print $3}')
        mkdir -p out/pgo
        llvm-profdata merge --text pgo/merged.profdata -o out/pgo/profile.proftext
        # The tag as written (three signature letters, the version), found and replaced as plain
        # text by awk: Git for Windows' grep and sed missed these patterns.
        tag=$(awk 'match($0, /B9[a-z][a-z][a-z][0-9][0-9][0-9][0-9][0-9][0-9]/) {
                       print substr($0, RSTART + 2, 9); exit }' out/pgo/profile.proftext)
        stamp=${tag:3}
        if [[ -n $here && -n $stamp && $here != "$stamp" ]]; then
            awk -v from="B9$tag" -v to="B9${tag:0:3}$here" '{
                     out = ""; while ((i = index($0, from)) > 0) {
                         out = out substr($0, 1, i - 1) to; $0 = substr($0, i + length(from)) }
                     print out $0 }' out/pgo/profile.proftext > out/pgo/stamped.proftext
            llvm-profdata merge out/pgo/stamped.proftext -o out/pgo/new.profdata
            if ! cmp -s out/pgo/new.profdata out/pgo/merged.profdata; then mv out/pgo/new.profdata out/pgo/merged.profdata; fi
            pgo_dir=$PWD/out/pgo
            echo "PGO profile: libc++ names from $stamp renamed for this compiler's $here"
        fi
        rm -f out/pgo/profile.proftext out/pgo/stamped.proftext out/pgo/new.profdata
    fi
    # perf7: BB_OPT=2|3: optimization level of the RelWithDebInfo build (CMake's default is -O2).
    opt="-O${BB_OPT:-2} -g -DNDEBUG"
    cmake -S gpu -B out/gpu -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBB_PGO="$pgo" \
        -DBB_PGO_DIR="$pgo_dir" -DBB_LTO="${BB_LTO:-OFF}" -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
        -DCMAKE_C_FLAGS_RELWITHDEBINFO="$opt" -DCMAKE_CXX_FLAGS_RELWITHDEBINFO="$opt" >/dev/null
    echo "GPU library and loader: LTO ${BB_LTO:-OFF}, PGO $pgo, -O${BB_OPT:-2}"
    if ! ninja -C out/gpu bb-probe bb-gpu-capabilities bb-play > out/gpu-build.log 2>&1; then
        awk 'substr($0, 1, 1) != "["' out/gpu-build.log | tail -40 >&2 || true
        echo 'Build failed (full log: out/gpu-build.log)' >&2; exit 1
    fi
    cp out/gpu/bb-probe.exe out/gpu/bb-gpu-capabilities.exe out/gpu/bb-play.exe out/
    # (the in-game menu's Journal paper: bb-probe reads it from its own folder)
    cp gpu/shim/assets/journal_paper.png out/
    if [[ $pgo == use ]]; then
        # How far the code has moved from the profile: clang's per-file counts of functions
        # changed since it was recorded (out of date) or added (no data). Only the files
        # compiled in this build: a full build (CI, a clean out/) gives the whole picture.
        profiled=$(llvm-profdata show pgo/merged.profdata 2>/dev/null | awk '/^Total functions:/ {print $3}')
        # BB_PGO_MAX_UNMATCHED=<percent> (the GitHub build): more than that unmatched fails the
        # build, so a release never ships mostly without its profile.
        awk -v profiled="${profiled:-0}" -v limit="${BB_PGO_MAX_UNMATCHED:-}" '
             /(hash mismatch|no profile data available for function)/ {
                 file=$0; sub(/^warning: /, "", file); sub(/: (no profile data|function control flow).*/, "", file)
                 sub(/^.*\/(gpu|src|tools|packaging)\//, "", file)
                 if ($0 ~ /hash mismatch/) stale++; else added++
                 sf[file]++
             }
             /^\[[0-9]+\/[0-9]+\] / { compiled++ }
             END {
                 if (!compiled) exit
                 printf "PGO profile: %d functions changed and %d are new since the profile, in the %d steps built now", stale, added, compiled
                 if (profiled) printf " (%.1f%% of the %d profiled)", 100*(stale+added)/profiled, profiled
                 printf "\n"
                 for (f in sf) printf "%d %s\n", sf[f], f | "sort -rn | head -5 | sed \"s/^/  /\""
                 close("sort -rn | head -5 | sed \"s/^/  /\"")
                 if (limit != "" && profiled && 100*(stale+added)/profiled > limit+0) {
                     printf "PGO profile: more than %s%% unmatched (BB_PGO_MAX_UNMATCHED): build stopped\n", limit
                     exit 3
                 }
             }' out/gpu-build.log || exit 1
    fi
    echo "Built $PWD/out/bb-probe.exe"
    exit 0
    ;;
esac
if [[ -z ${CC:-} ]]; then
    CC=$(command -v clang || command -v cc || command -v gcc || true)
    if [[ -z $CC ]]; then
        for candidate in /nix/store/*-gcc-wrapper-*/bin/gcc; do
            if [[ -x $candidate ]]; then CC=$candidate; break; fi
        done
    fi
fi
if [[ -z ${CC:-} ]]; then echo 'Install GCC/Clang or set CC.' >&2; exit 1; fi
# Dependencies come from pkg-config (Vulkan loader/headers, SDL3). On NixOS the
# environment is provided by shell.nix; re-enter it automatically if needed.
if ! { command -v pkg-config >/dev/null && pkg-config --exists vulkan sdl3 && command -v cmake >/dev/null && command -v ninja >/dev/null; }; then
    if [[ -z ${BB_IN_NIX_SHELL:-} ]] && command -v nix-shell >/dev/null; then
        exec env BB_IN_NIX_SHELL=1 nix-shell shell.nix --run "bash build.sh $*"
    fi
    echo 'Need pkg-config with vulkan and sdl3, cmake and ninja (see shell.nix).' >&2; exit 1
fi
# (FFmpeg's decoder: runtime_ajm.c calls it itself, not only through the GPU library)
read -r -a includes <<< "$(pkg-config --cflags vulkan sdl3 libavcodec libavutil)"
read -r -a libraries <<< "$(pkg-config --libs vulkan sdl3 libavcodec libavutil)"
# GPU library (shadPS4 video core + drivers), built by CMake into out/gpu/libbbgpu.so.
# BB_PGO: generate (instrumented build that writes pgo/ while the game runs), use, off.
# Default: use the profile in pgo/ when there is one. BB_LTO=OFF disables link-time optimization.
# BB_PGO_DIR: the profile's folder (default pgo/; the Linux profile is pgo-linux/, recorded on Linux: the Windows one
# in pgo/ names Windows-only code and misses Linux-only code).
pgo_dir=${BB_PGO_DIR:-$PWD/pgo}
pgo=${BB_PGO:-}
if [[ -z $pgo ]]; then
    if [[ -n $(find "$pgo_dir" -name '*.gcda' -print -quit 2>/dev/null) ]]; then pgo=use; else pgo=off; fi
fi
mkdir -p "$pgo_dir"
# Submodules (git clone --recursive, or: git submodule update --init) and this port's changes
# to FSR-Vulkan (gpu/patches/fsr-vulkan), applied to its working tree once.
if [[ ! -f gpu/third_party/fsr-vulkan/CMakeLists.txt || ! -f gpu/third_party/imgui/imgui.h ]]; then
    git submodule update --init --recursive
fi
for patch in gpu/patches/fsr-vulkan/*.patch; do
    if ! git -C gpu/third_party/fsr-vulkan apply --reverse --check "$PWD/$patch" 2>/dev/null; then
        git -C gpu/third_party/fsr-vulkan apply "$PWD/$patch"
    fi
done
# clang as on Windows (the same compiler for both builds) when it is installed; CXX overrides.
cxx=${CXX:-$(command -v clang++ || command -v c++ || true)}
cmake -S gpu -B out/gpu -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBB_PGO="$pgo" \
    -DBB_LTO="${BB_LTO:-ON}" -DBB_PGO_DIR="$pgo_dir" -DCMAKE_C_COMPILER="$CC" -DCMAKE_CXX_COMPILER="$cxx" >/dev/null
echo "GPU library: PGO $pgo, LTO ${BB_LTO:-ON}"
# A failed GPU build must stop here: an older libbbgpu.so would otherwise be used silently.
if ! ninja -C out/gpu bbgpu > out/gpu-build.log 2>&1; then
    # (the errors first: with PGO, "no profile data" warnings can fill the tail)
    grep -E 'error:|FAILED:|undefined (symbol|reference)' out/gpu-build.log | head -30 >&2
    grep -v '^\[' out/gpu-build.log | grep -v 'no profile data available' | tail -20 >&2
    echo 'GPU library build failed (full log: out/gpu-build.log)' >&2; exit 1
fi
# $ORIGIN/gpu: packaged copies keep the library next to the binary without patching it. $ORIGIN/lib: the libraries
# an AppImage bundles (packaging/linux/appimage.sh); an RPATH (--disable-new-dtags), not a RUNPATH, so it is also
# searched for the libraries' own dependencies, without LD_LIBRARY_PATH (which the launcher's WebKitGTK would see).
gpu=(-Lout/gpu -lbbgpu -Wl,--disable-new-dtags -Wl,-rpath,'$ORIGIN/gpu' -Wl,-rpath,'$ORIGIN/lib' -Wl,-rpath,"$PWD/out/gpu" -rdynamic)
runtime=(src/runtime*.c)
# Third-party decoders: compiled once, without this project's -Werror policy.
atrac9=(third_party/LibAtrac9/C/src/*.c)
if [[ ! -f out/libatrac9.a || -n $(find third_party/LibAtrac9/C/src -newer out/libatrac9.a -name '*.c') ]]; then
    rm -rf out/atrac9 && mkdir -p out/atrac9
    for source in "${atrac9[@]}"; do "$CC" -std=c99 -O2 -g -w -c "$source" -o "out/atrac9/$(basename "${source%.c}").o"; done
    ar rcs out/libatrac9.a out/atrac9/*.o
fi
# The ISA emulator runs inside guest code and must not touch XMM/YMM registers.
"$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -mgeneral-regs-only -Isrc -c src/isa_emulate.c -o out/isa_emulate.o
# Zydis: the game code's function table (red_zone.c), which the code patches check their sites against.
if pkg-config --exists zydis; then zydis=($(pkg-config --libs zydis)); else zydis=(-lZydis -lZycore); fi
"$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -no-pie "${includes[@]}" -I. -Isrc src/probe.c src/red_zone.c "${runtime[@]}" src/vulkan_smoke.c src/cpu_check.c src/isa_rewrite.c out/isa_emulate.o out/libatrac9.a -lm "${gpu[@]}" "${libraries[@]}" "${zydis[@]}" -o out/bb-probe
cp gpu/shim/assets/journal_paper.png out/ # (the in-game menu's Journal paper, read from bb-probe's folder)
echo "Built $PWD/out/bb-probe"
# GPU check for run.sh (live_resolution=auto): links only the Vulkan loader.
"$CC" -std=c11 -O2 -Wall -Wextra -Werror tools/gpu_capabilities.c "${libraries[@]}" -o out/bb-gpu-capabilities
if [[ ${1:-} == --test ]]; then
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread "${includes[@]}" -I. -Isrc tests/test_pad.c "${libraries[@]}" -Wl,--unresolved-symbols=ignore-all -o out/pad-test
    out/pad-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_runtime.c "${runtime[@]}" out/libatrac9.a -lm "${gpu[@]}" "${libraries[@]}" -o out/runtime-test
    out/runtime-test
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -Isrc tests/test_file_mods.c -o out/file-mods-test
    out/file-mods-test
    # The save commit (runtime_file.c) under a failing write, a held target and a reader with delete sharing.
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_file_commit.c -o out/file-commit-test
    out/file-commit-test out/file-commit-scratch
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_sema.c "${runtime[@]}" out/libatrac9.a -lm "${gpu[@]}" "${libraries[@]}" -o out/sema-test
    out/sema-test
    "$CC" -std=c11 -D_GNU_SOURCE -O2 -g -Wall -Wextra -Werror -I. -Isrc tests/test_content.c src/runtime_content.c -o out/content-test
    out/content-test
    # The patched size rule and the scaled / native decision bb-probe, the scene size and the upscaler share.
    "$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -I. tests/test_sizes.c -o out/sizes-test
    out/sizes-test
    # The AudioOut queue level control (silence only when the device ran dry, the adaptive cushion, backlog drops).
    "$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -I. -Isrc tests/test_audio_level.c -o out/audio-level-test
    out/audio-level-test
    # The cheats' table and their switching in a running image (one locked write, the gate, a detour, kept switches).
    "$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -pthread -I. -Isrc tests/test_cheats_live.c src/runtime_cheats.c -o out/cheats-live-test
    out/cheats-live-test
    # U1's ultrawide camera check (the flashlight's square camera kept, mirrored reflections widened): runs the emitted stubs.
    "$CC" -std=c11 -O2 -g -Wall -Wextra -Werror tests/test_ultrawide_u1_guard.c -o out/ultrawide-u1-test
    out/ultrawide-u1-test
    # The emulator against the real instructions (skips on a CPU without BMI1/LZCNT/MOVBE/F16C) and the site locator.
    "$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -mbmi -mlzcnt -mmovbe -mf16c -Isrc tests/test_isa_emulate.c out/isa_emulate.o -o out/isa-emulate-test
    out/isa-emulate-test
    "$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -Isrc tests/test_isa_stub.c src/isa_rewrite.c out/isa_emulate.o -o out/isa-stub-test
    out/isa-stub-test
    python3 -m unittest tests/test_isa_rewrite.py
fi
