#!/usr/bin/env bash
# The libraries the port needs that Ubuntu 22.04 has too old or not at all, built from source into /opt/deps with clang
# and libc++ (Containerfile). C++ libraries are static and position independent (linked into libbbgpu.so with libc++);
# SDL3 and FFmpeg are shared (bundled into the AppImage beside the port, as before).
# Versions: those Arch builds the port with (2026-11-30), so the portable build compiles what was tested.
set -euo pipefail
# SDL3's X11 back end needs these too (the Containerfile's package step stays cached).
apt-get update -qq && apt-get install -y --no-install-recommends libxtst-dev libxinerama-dev >/dev/null
P=/opt/deps
SRC=/tmp/deps-src
mkdir -p "$P" "$SRC"
export CC=clang CXX=clang++
export CFLAGS="-O2 -fPIC" CXXFLAGS="-O2 -fPIC -stdlib=libc++" LDFLAGS="-stdlib=libc++ -fuse-ld=lld"
export PKG_CONFIG_PATH="$P/lib/pkgconfig:$P/share/pkgconfig"
J=$(nproc)
cm() { # cmake configure + build + install from a source dir: cm <dir> [args...]
    local dir=$1; shift
    cmake -S "$dir" -B "$dir/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$P" \
        -DCMAKE_PREFIX_PATH="$P" -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DBUILD_SHARED_LIBS=OFF "$@"
    cmake --build "$dir/build" -j"$J"
    cmake --install "$dir/build"
}
fetch() { # fetch <url> <dir>: a release tarball unpacked into $SRC/<dir>
    mkdir -p "$SRC/$2"
    curl -fsSL "$1" | tar -xz --strip-components=1 -C "$SRC/$2"
}
git_at() { # git_at <url> <tag> <dir>
    git clone -q --depth 1 --branch "$2" "$1" "$SRC/$3"
}

# Vulkan headers (and vulkan.hpp) of the version the port is written against; the loader stays the system's.
git_at https://github.com/KhronosGroup/Vulkan-Headers.git v1.4.363 vulkan-headers
cm "$SRC/vulkan-headers"

# SDL3 (shared, bundled): the window, input and audio. Wayland and X11, PipeWire/PulseAudio/ALSA loaded at run time.
git_at https://github.com/libsdl-org/SDL.git release-3.4.20 sdl3
cm "$SRC/sdl3" -DBUILD_SHARED_LIBS=ON -DSDL_STATIC=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF \
    -DCMAKE_CXX_FLAGS="-O2 -fPIC" -DCMAKE_SHARED_LINKER_FLAGS="-fuse-ld=lld"

# FFmpeg (shared, bundled; LGPL, no programs or documentation): the game movies.
git_at https://github.com/FFmpeg/FFmpeg.git n9.1 ffmpeg
(cd "$SRC/ffmpeg" && ./configure --prefix="$P" --cc=clang --cxx=clang++ --enable-shared --disable-static \
    --disable-programs --disable-doc --disable-debug --enable-pic --disable-xlib --disable-libxcb --disable-sdl2 \
    --disable-vaapi --disable-vdpau --disable-autodetect >/dev/null && make -j"$J" >/dev/null && make install >/dev/null)

# C++ libraries: static, libc++.
git_at https://github.com/fmtlib/fmt.git 12.2.0 fmt
cm "$SRC/fmt" -DFMT_TEST=OFF -DFMT_DOC=OFF
git_at https://github.com/zyantific/zydis.git v4.1.1 zydis
(cd "$SRC/zydis" && git submodule update -q --init --depth 1)
# Zycore (its submodule) installed on its own: zydis-config.cmake asks for it by find_dependency(Zycore).
cm "$SRC/zydis/dependencies/zycore" -DZYCORE_BUILD_EXAMPLES=OFF -DZYCORE_BUILD_TESTS=OFF
# (its install leaves out the headers: copied, with the generated export header)
cp -r "$SRC/zydis/dependencies/zycore/include/." "$P/include/"
find "$SRC/zydis/dependencies/zycore/build" -maxdepth 1 -name '*.h' -exec cp {} "$P/include/" \;
# (its imported target carries no include folder: Zydis is told where the headers went)
CFLAGS="$CFLAGS -I$P/include" cm "$SRC/zydis" -DZYAN_SYSTEM_ZYCORE=ON -DZYDIS_BUILD_EXAMPLES=OFF -DZYDIS_BUILD_TOOLS=OFF -DZYDIS_BUILD_DOXYGEN=OFF -DZYDIS_BUILD_TESTS=OFF
git_at https://github.com/Tessil/robin-map.git v1.4.1 robin-map
cm "$SRC/robin-map"
git_at https://github.com/nlohmann/json.git v3.12.0 json
cm "$SRC/json" -DJSON_BuildTests=OFF
git_at https://github.com/miniupnp/miniupnp.git miniupnpc_2_3_3 miniupnp
cm "$SRC/miniupnp/miniupnpc" -DUPNPC_BUILD_STATIC=ON -DUPNPC_BUILD_SHARED=OFF -DUPNPC_BUILD_TESTS=OFF \
    -DUPNPC_BUILD_SAMPLE=OFF
git_at https://github.com/protocolbuffers/protobuf.git v36.1 protobuf
(cd "$SRC/protobuf" && git submodule update -q --init --depth 1)
cm "$SRC/protobuf" -Dprotobuf_BUILD_TESTS=OFF -Dprotobuf_ABSL_PROVIDER=module -Dprotobuf_BUILD_CONFORMANCE=OFF \
    -Dprotobuf_BUILD_EXAMPLES=OFF -DABSL_PROPAGATE_CXX_STD=ON

# Boost: headers only (Boost::headers).
fetch https://archives.boost.io/release/1.88.0/source/boost_1_88_0.tar.gz boost
(cd "$SRC/boost" && ./bootstrap.sh --with-toolset=clang >/dev/null && \
    ./b2 -j"$J" --prefix="$P" --with-headers install >/dev/null 2>&1 || ./b2 -j"$J" --prefix="$P" headers install >/dev/null)

# glslang (the tool): the port's host shaders.
git_at https://github.com/KhronosGroup/glslang.git vulkan-sdk-1.4.363.0 glslang
cm "$SRC/glslang" -DENABLE_OPT=OFF -DGLSLANG_TESTS=OFF -DBUILD_EXTERNAL=OFF -DENABLE_GLSLANG_BINARIES=ON

rm -rf "$SRC"
echo "deps ready in $P"
