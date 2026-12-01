#!/usr/bin/env bash
# The portable Linux build: dist/portable/uncharted-linux.tar.zst and Uncharted-x86_64.AppImage built on Ubuntu 22.04
# (glibc 2.35) in a container, so they run on every distribution with glibc 2.35 or newer (Ubuntu 22.04+, Mint 21+,
# Debian 12+, Fedora, Arch, SteamOS ...). The C++ runtime (LLVM's libc++) is linked statically: no libstdc++ version
# requirement on the player's system. The base image (Containerfile: clang, libc++, the libraries built by deps.sh) is
# made once and reused.
#   bash packaging/linux/portable/build.sh            (needs podman; DLSS_SDK_ROOT, VMA_DIR, LAUNCHER as below)
#   DLSS_SDK_ROOT  a checkout of github.com/NVIDIA/DLSS (include/, lib/Linux_x86_64/): DLSS is packaged when set
#   VMA_DIR        a folder with include/vma/vk_mem_alloc.h (VulkanMemoryAllocator 3.5.0; default ~/.local/vma)
#   LAUNCHER       the launcher's linux-x64 binary (default launcher-cs/out/uncharted-launcher)
#   CPUSET         CPUs the build may use (podman --cpuset-cpus, e.g. 6,7,14,15), so a game test keeps the others
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")" && pwd)
repo=$(cd -- "$here/../../.." && pwd)
image=localhost/uncharted-portable-base:22.04
vma=${VMA_DIR:-$HOME/.local/vma}
launcher=${LAUNCHER:-$repo/launcher-cs/out/uncharted-launcher}
out=$repo/dist/portable
command -v podman >/dev/null || { echo 'Needs podman (sudo pacman -S podman)' >&2; exit 1; }
[[ -f $vma/include/vma/vk_mem_alloc.h ]] || { echo "No include/vma/vk_mem_alloc.h in $vma (VMA_DIR)" >&2; exit 1; }
limit=(); [[ -n ${CPUSET:-} ]] && limit=(--cpuset-cpus "$CPUSET")
if ! podman image exists "$image" || [[ ${REBUILD_BASE:-0} == 1 ]]; then
    podman build "${limit[@]}" -t "$image" -f "$here/Containerfile" "$here"
fi
mkdir -p "$out"
commit=$(git -C "$repo" rev-parse --short HEAD)
branch=$(git -C "$repo" rev-parse --abbrev-ref HEAD)
mounts=(-v "$repo:/src:ro" -v "$vma:/opt/vma:ro" -v "$out:/out")
# (the AppImage runtime appimage.sh fetched once, when it is here: not in the copy of the sources)
[[ -f $repo/packaging/.cache/runtime-x86_64 ]] && mounts+=(-v "$repo/packaging/.cache/runtime-x86_64:/opt/runtime-x86_64:ro")
[[ -n ${DLSS_SDK_ROOT:-} ]] && mounts+=(-v "$DLSS_SDK_ROOT:/opt/dlss:ro")
[[ -f $launcher ]] && mounts+=(-v "$launcher:/opt/launcher/uncharted-launcher:ro")
podman run --rm "${limit[@]}" "${mounts[@]}" -e BB_PACKAGE_COMMIT="$branch $commit" -e HAS_DLSS="${DLSS_SDK_ROOT:+1}" \
    "$image" bash -euo pipefail -c '
    # A copy of the sources (the ones checked in, with their submodules), so the host'"'"'s out/ is never touched.
    mkdir -p /build && cd /src && git ls-files --recurse-submodules -z | (cd /src && tar --null -T - -cf -) | tar -xf - -C /build
    cd /build
    git config --global --add safe.directory "*"
    export PATH=/opt/tools/bin:/opt/deps/bin:$PATH
    [[ -f /opt/runtime-x86_64 ]] && export APPIMAGE_RUNTIME=/opt/runtime-x86_64
    export PKG_CONFIG_PATH=/opt/deps/lib/pkgconfig:/opt/deps/share/pkgconfig
    export CMAKE_PREFIX_PATH=/opt/deps:/opt/vma
    export LD_LIBRARY_PATH=/opt/deps/lib
    # libc++, linked statically and not exported: no C++ runtime needed from the system.
    export CXXFLAGS="-stdlib=libc++" CFLAGS=""
    # (-L: zydis-targets.cmake links its Zycore as a bare -lZycore)
    export LDFLAGS="-stdlib=libc++ -static-libstdc++ -Wl,--exclude-libs,libc++.a:libc++abi.a -fuse-ld=lld -L/opt/deps/lib"
    # (SDL3'"'"'s sdl3.pc adds -Wl,-rpath,/opt/deps/lib -Wl,--enable-new-dtags: a build-only folder, and a RUNPATH where
    # bb-probe needs an RPATH ($ORIGIN/lib, build.sh) that also covers libbbgpu'"'"'s libraries; taken out here)
    sed -i -E "s/ -Wl,-rpath,\\\$\{libdir\}//; s/ -Wl,--enable-new-dtags//" /opt/deps/lib/pkgconfig/sdl3.pc
    grep -q "rpath\|dtags" /opt/deps/lib/pkgconfig/sdl3.pc && { echo "sdl3.pc still sets an rpath" >&2; exit 1; }
    # PGO with the Linux profile and LTO, as the local release build: a profile this clang cannot read stops the build
    # (a release must not quietly lose PGO); how much of it no longer matches the code is printed.
    llvm-profdata show pgo-linux/merged.profdata | tail -3 || { echo "pgo-linux/merged.profdata: not readable by $(clang --version | head -1)" >&2; exit 1; }
    BB_PGO=use BB_PGO_DIR=/build/pgo-linux BB_LTO=ON bash build.sh
    echo "PGO: $(grep -cE "no profile data" out/gpu-build.log) functions without profile data, $(grep -cE "hash mismatch" out/gpu-build.log) changed since the profile"
    if [[ $HAS_DLSS == 1 ]]; then
        # (NVIDIA'"'"'s libnvsdk_ngx.a is built against libstdc++: the bridge, a C interface loaded by dlopen, links GCC'"'"'s
        # libstdc++ statically and hidden, apart from the port'"'"'s libc++)
        CXX=clang++ CXXFLAGS="-O2" LDFLAGS="-static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL -fuse-ld=lld" \
            VULKAN_INCLUDE=/opt/deps/include DLSS_SDK_ROOT=/opt/dlss bash packaging/linux/build_dlss.sh
    fi
    [[ -f /opt/launcher/uncharted-launcher ]] && mkdir -p launcher-cs/out && cp /opt/launcher/uncharted-launcher launcher-cs/out/
    bash packaging/linux/package.sh
    bash packaging/linux/appimage.sh
    cp dist/uncharted-linux.tar.zst dist/Uncharted-x86_64.AppImage /out/
    echo "== requirements of the built binaries (highest versions):"
    for f in out/bb-probe out/gpu/libbbgpu.so out/libbbport_dlss.so; do [[ -f $f ]] && objdump -T "$f"; done 2>/dev/null \
        | grep -oE "GLIBC_[0-9.]+|GLIBCXX_[0-9.]+|CXXABI_[0-9.]+" | sort -t_ -k2 -V -u | tail -4
'
echo "Portable build: $out"
