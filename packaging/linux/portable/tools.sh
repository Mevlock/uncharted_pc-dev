#!/usr/bin/env bash
# The two tools the launcher's FSR 4 download builds the faster passes with (launcher/fsr4_opt.py), packaged in bin/:
# spirv-cross and glslangValidator, the same SDK release as the Arch packages the Linux FSR 4 path was checked with
# (1.4.363.0). Built into /opt/tools with libc++ linked statically, so they need nothing from the player's system but
# glibc. (A separate image step from deps.sh: the libraries' step stays cached.)
set -euo pipefail
P=/opt/tools
SRC=/tmp/tools-src
mkdir -p "$P" "$SRC"
export CC=clang CXX=clang++
export CXXFLAGS="-O2 -stdlib=libc++" LDFLAGS="-stdlib=libc++ -static-libstdc++ -fuse-ld=lld"
cm() { # cm <dir> [args...]
    local dir=$1; shift
    cmake -S "$dir" -B "$dir/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$P" \
        -DBUILD_SHARED_LIBS=OFF "$@"
    cmake --build "$dir/build" -j"$(nproc)"
    cmake --install "$dir/build"
}
git clone -q --depth 1 --branch vulkan-sdk-1.4.363.0 https://github.com/KhronosGroup/SPIRV-Cross.git "$SRC/spirv-cross"
cm "$SRC/spirv-cross" -DSPIRV_CROSS_CLI=ON -DSPIRV_CROSS_ENABLE_TESTS=OFF -DSPIRV_CROSS_SHARED=OFF
git clone -q --depth 1 --branch vulkan-sdk-1.4.363.0 https://github.com/KhronosGroup/glslang.git "$SRC/glslang"
cm "$SRC/glslang" -DENABLE_OPT=OFF -DGLSLANG_TESTS=OFF -DBUILD_EXTERNAL=OFF -DENABLE_GLSLANG_BINARIES=ON
rm -rf "$SRC"
for t in spirv-cross glslangValidator; do
    ldd "$P/bin/$t" | grep -q 'libc++' && { echo "$t links libc++ dynamically" >&2; exit 1; }
done
echo "tools: $(ls "$P/bin" | tr '\n' ' ')"
