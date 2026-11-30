#!/usr/bin/env bash
# Linux package (first test builds): dist/uncharted-linux/ and dist/uncharted-linux.tar.zst from a build.sh build.
# bin/bb-probe and bin/gpu/libbbgpu.so (bb-probe finds it by its rpath $ORIGIN/gpu), run.py with the preparation
# scripts, the shaders, and play.sh to start a game. The system libraries come from the distribution
# (README-linux.txt lists the Arch / CachyOS packages). No launcher yet: the settings are bbport.ini next to run.py.
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
[[ -x out/bb-probe && -f out/gpu/libbbgpu.so ]] || { echo 'Build first: bash build.sh' >&2; exit 1; }
dest=dist/uncharted-linux
rm -rf "$dest"
mkdir -p "$dest/bin/gpu" "$dest/scripts"
cp out/bb-probe "$dest/bin/"
[[ -x out/bb-gpu-capabilities ]] && cp out/bb-gpu-capabilities "$dest/bin/"
cp out/gpu/libbbgpu.so "$dest/bin/gpu/"
# DLSS (packaging/linux/build_dlss.sh): the bridge and NVIDIA's snippets beside bb-probe, where vk_dlss.cpp looks.
if [[ -f out/libbbport_dlss.so ]] && compgen -G 'out/libnvidia-ngx-dlss.so.*' >/dev/null; then
    cp out/libbbport_dlss.so out/libnvidia-ngx-dlss*.so.* "$dest/bin/"
    [[ -f out/NVIDIA-DLSS-LICENSE.txt ]] && cp out/NVIDIA-DLSS-LICENSE.txt "$dest/"
    echo "DLSS: bridge and $(cd out && ls libnvidia-ngx-dlss*.so.* | tr '\n' ' ')packaged"
else
    echo "DLSS: not packaged (no out/libbbport_dlss.so: packaging/linux/build_dlss.sh)"
fi
# (the in-game menu's Journal paper: bb-probe reads it from its own folder)
cp gpu/shim/assets/journal_paper.png "$dest/bin/"
cp scripts/*.py "$dest/scripts/"
# The FSR 4 download and build (the launcher's button: scripts/fsr4_opt.py) and the two tools it builds the faster
# passes with, from the system (spirv-cross, glslang packages); appimage.sh bundles their libraries.
cp launcher/fsr4_opt.py "$dest/scripts/"
for tool in spirv-cross glslangValidator; do
    if command -v "$tool" >/dev/null; then cp "$(command -v "$tool")" "$dest/bin/"; else echo "FSR 4: $tool not found (not packaged)"; fi
done
cp run.py LICENSE "$dest/"
cp -r shaders "$dest/"
cp packaging/linux/play.sh "$dest/"
# The new launcher (launcher-cs, linux-x64, built on Windows by launcher-cs/build.ps1 -Rid linux-x64) when it is there.
if [[ -f launcher-cs/out/uncharted-launcher ]]; then cp launcher-cs/out/uncharted-launcher "$dest/"; chmod +x "$dest/uncharted-launcher"; fi
# (the launcher's window icon: LinuxHost reads uncharted.png from its own folder)
cp launcher/uncharted.png "$dest/"
cp packaging/linux/README-linux.txt "$dest/README.txt"
chmod +x "$dest/play.sh" "$dest/bin/bb-probe"
# (BB_PACKAGE_COMMIT="<branch> <commit>": a build from a copy of the sources made elsewhere)
commit=$(git rev-parse --short HEAD 2>/dev/null || echo unknown)
branch=$(git rev-parse --abbrev-ref HEAD 2>/dev/null || echo unknown)
if [[ -n ${BB_PACKAGE_COMMIT:-} ]]; then read -r branch commit <<< "$BB_PACKAGE_COMMIT"; fi
printf '%s %s\n' "$branch" "$commit" > "$dest/commit.txt"
find "$dest" -name __pycache__ -prune -exec rm -r {} +
tar -C dist -cf - uncharted-linux | zstd -q -T0 -19 -o dist/uncharted-linux.tar.zst -f
echo "Package: $PWD/dist/uncharted-linux.tar.zst ($(du -h dist/uncharted-linux.tar.zst | cut -f1), $branch $commit)"
