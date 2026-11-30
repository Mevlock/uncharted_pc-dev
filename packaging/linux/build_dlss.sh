#!/usr/bin/env bash
# Builds libbbport_dlss.so (gpu/dlss_bridge, the only code that uses the NVIDIA DLSS SDK) and puts it with NVIDIA's
# DLSS snippets next to out/bb-probe: libnvidia-ngx-dlss.so.<version> (Super Resolution) and
# libnvidia-ngx-dlssg.so.<version> (Frame Generation). package.sh ships them in bin/. The driver's own NGX runtime
# (libnvidia-ngx.so.1, nvidia-utils) loads the snippets from that directory.
# Needs a checkout of https://github.com/NVIDIA/DLSS (include/, lib/Linux_x86_64/), the tag the Windows build uses:
#   git clone --depth 1 --branch v310.9.16 --filter=blob:none --sparse https://github.com/NVIDIA/DLSS.git <dir>
#   git -C <dir> sparse-checkout set --no-cone /include/ /lib/Linux_x86_64/ /LICENSE.txt
#   DLSS_SDK_ROOT=<dir> bash packaging/linux/build_dlss.sh
# No Reflex PC Latency Stats on Linux (they are Windows ETW): the bridge is built without bbport_pclstats.cpp.
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
sdk=${DLSS_SDK_ROOT:?Set DLSS_SDK_ROOT to a checkout of github.com/NVIDIA/DLSS}
[[ -f $sdk/lib/Linux_x86_64/libnvsdk_ngx.a ]] || { echo "No lib/Linux_x86_64/libnvsdk_ngx.a in $sdk" >&2; exit 1; }
cmake -S gpu/dlss_bridge -B out/dlss-bridge -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER="${CXX:-clang++}" \
    -DDLSS_SDK_ROOT="$sdk" -DVULKAN_INCLUDE="${VULKAN_INCLUDE:-/usr/include}" >/dev/null
cmake --build out/dlss-bridge
cp out/dlss-bridge/libbbport_dlss.so out/
shopt -s nullglob
snippets=("$sdk"/lib/Linux_x86_64/rel/libnvidia-ngx-dlss.so.* "$sdk"/lib/Linux_x86_64/rel/libnvidia-ngx-dlssg.so.*)
[[ ${#snippets[@]} -gt 0 ]] || { echo "No libnvidia-ngx-dlss*.so.* in $sdk/lib/Linux_x86_64/rel" >&2; exit 1; }
rm -f out/libnvidia-ngx-dlss.so.* out/libnvidia-ngx-dlssg.so.*
cp "${snippets[@]}" out/
cp "$sdk/LICENSE.txt" out/NVIDIA-DLSS-LICENSE.txt
echo "DLSS bridge ready: out/libbbport_dlss.so with $(cd out && ls libnvidia-ngx-dlss*.so.* | tr '\n' ' ')"
