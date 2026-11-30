#!/usr/bin/env bash
# dist/Uncharted-x86_64.AppImage from the Linux package (packaging/linux/package.sh first): one file with the game,
# the scripts, the launcher and the game's own libraries. A classic AppDir packed as squashfs behind AppImage's
# type-2 runtime (what appimagetool does).
#
# Bundled: every library bb-probe, libbbgpu.so and bb-gpu-capabilities need (ldd), into bin/lib, which bb-probe
# reaches through its RPATH ($ORIGIN/lib, build.sh). Not bundled (the system's, as AppImage's exclude list): glibc,
# libstdc++/libgcc_s (the GPU driver loaded into the game may need the system's newer one), the Vulkan loader and
# the graphics stack (GL, EGL, DRM, GBM), X11/xcb/Wayland, audio (ALSA, PulseAudio, PipeWire: SDL loads them
# itself), D-Bus/systemd, zlib, fontconfig/freetype/harfbuzz.
# The AppImage needs at least this build machine's glibc (Arch: 2.44): a release for older distributions is built in
# an older one (container).
#   APPIMAGE_RUNTIME  the type-2 runtime file (default: packaging/.cache/runtime-x86_64, fetched once from
#                     github.com/AppImage/type2-runtime)
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
pkg=dist/uncharted-linux
[[ -x $pkg/bin/bb-probe && -f $pkg/bin/gpu/libbbgpu.so ]] || { echo 'Make the package first: bash packaging/linux/package.sh' >&2; exit 1; }
command -v mksquashfs >/dev/null || { echo 'Need mksquashfs (squashfs-tools).' >&2; exit 1; }
readelf -d "$pkg/bin/bb-probe" | grep -q 'RPATH.*\$ORIGIN/lib' ||
    { echo 'bb-probe has no RPATH $ORIGIN/lib: rebuild it with this build.sh' >&2; exit 1; }

appdir=out/appimage/AppDir
port=$appdir/usr/share/uncharted
rm -rf out/appimage
mkdir -p "$port" "$appdir/usr/share/applications" "$appdir/usr/share/icons/hicolor/256x256/apps"
cp -a "$pkg/." "$port/"
lib=$port/bin/lib
mkdir -p "$lib"

# The libraries (sonames as ldd names them), except the system's.
exclude='^(ld-linux.*|libc|libm|libdl|libpthread|librt|libresolv|libutil|libanl|libnsl|libmvec|libBrokenLocale|libstdc\+\+|libgcc_s|libvulkan|libGL|libGLX|libEGL|libGLdispatch|libOpenGL|libgbm|libdrm|libX11|libX11-xcb|libxcb.*|libXau|libXdmcp|libXext|libXrender|libXfixes|libxshmfence|libwayland-.*|libasound|libpulse.*|libpipewire-.*|libdbus-1|libsystemd|libudev|libz|libfontconfig|libfreetype|libharfbuzz.*)\.so'
count=0
while read -r soname path; do
    [[ -f $path ]] || continue
    soname=${soname##*/}   # (the loader is listed by its path: /lib64/ld-linux-x86-64.so.2)
    if [[ $soname =~ $exclude ]]; then continue; fi
    [[ -e $lib/$soname ]] && continue
    cp -L "$path" "$lib/$soname"
    count=$((count + 1))
done < <(for elf in "$port/bin/bb-probe" "$port/bin/gpu/libbbgpu.so" "$port/bin/bb-gpu-capabilities" \
                    "$port/bin/spirv-cross" "$port/bin/glslangValidator"; do
             [[ -f $elf ]] && ldd "$elf"
         done | awk '$2 == "=>" && $3 ~ /^\// {print $1, $3}' | grep -v 'libbbgpu\.so' | sort -u)
echo "Bundled $count libraries ($(du -sh "$lib" | cut -f1))"
# Every library still found after bundling (none "not found"): checked from the AppDir with the bundled folder only.
if ldd "$port/bin/bb-probe" | grep -q 'not found'; then ldd "$port/bin/bb-probe" | grep 'not found' >&2; exit 1; fi

install -m755 packaging/linux/AppRun "$appdir/AppRun"
install -m644 packaging/linux/uncharted.desktop "$appdir/uncharted.desktop"
install -m644 packaging/linux/uncharted.desktop "$appdir/usr/share/applications/uncharted.desktop"
install -m644 launcher/uncharted.png "$appdir/uncharted.png"
install -m644 launcher/uncharted.png "$appdir/usr/share/icons/hicolor/256x256/apps/uncharted.png"
ln -sf uncharted.png "$appdir/.DirIcon"

runtime=${APPIMAGE_RUNTIME:-packaging/.cache/runtime-x86_64}
if [[ ! -s $runtime ]]; then
    mkdir -p "$(dirname -- "$runtime")"
    curl -fsSL --retry 3 -o "$runtime" https://github.com/AppImage/type2-runtime/releases/download/continuous/runtime-x86_64
fi
mksquashfs "$appdir" out/appimage/app.squashfs -comp zstd -Xcompression-level 19 -b 1M -noappend -all-root -quiet
out=dist/Uncharted-x86_64.AppImage
cat "$runtime" out/appimage/app.squashfs > "$out"
chmod +x "$out"
echo "AppImage: $PWD/$out ($(du -h "$out" | cut -f1), $(cat "$port/commit.txt"))"
